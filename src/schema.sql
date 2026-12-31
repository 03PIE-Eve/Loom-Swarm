-- 独立研究库的首版模式。运行号必须进入每个成员、消息和事件的关联键。
CREATE SCHEMA loom_swarm;
CREATE VIEW loom_swarm.schema_version AS SELECT 5 AS version;

CREATE TABLE loom_swarm.runs (
    run_id text PRIMARY KEY CHECK (run_id COLLATE "C" ~ '^[[:alnum:]_.-]{1,64}$'),
    seed bigint NOT NULL,
    budget bigint NOT NULL CHECK (budget >= 0),
    cursor bigint NOT NULL DEFAULT 0,
    clock_ms bigint NOT NULL DEFAULT 0 CHECK (clock_ms >= 0),
    closed boolean NOT NULL DEFAULT false
);

CREATE TABLE loom_swarm.members (
    run_id text NOT NULL REFERENCES loom_swarm.runs,
    name text NOT NULL CHECK (name COLLATE "C" ~ '^[[:alnum:]_.-]{1,64}$'),
    role text NOT NULL CHECK (role IN ('coordinator','counter','peer')),
    generation bigint NOT NULL DEFAULT 1,
    revision bigint NOT NULL DEFAULT 0,
    availability text NOT NULL DEFAULT 'active' CHECK (availability IN ('active','paused','retired')),
    handled bigint NOT NULL DEFAULT 0,
    PRIMARY KEY (run_id, name)
);

-- 信箱本身也是待发记录。回复只能引用同一运行的一份请求。
CREATE TABLE loom_swarm.messages (
    run_id text NOT NULL,
    id text NOT NULL,
    cause text,
    sender text NOT NULL,
    sender_generation bigint NOT NULL CHECK (sender_generation > 0),
    recipient text NOT NULL,
    recipient_generation bigint NOT NULL CHECK (recipient_generation > 0),
    document text,
    words bigint,
    bytes bigint,
    due_ms bigint NOT NULL DEFAULT 0 CHECK (due_ms >= 0),
    deadline_ms bigint CHECK (deadline_ms > due_ms),
    state text NOT NULL DEFAULT 'ready'
        CHECK (state IN ('ready','consumed','rejected','cancelled','retired','timed_out')),
    PRIMARY KEY (run_id, id),
    UNIQUE (run_id, cause),
    FOREIGN KEY (run_id, cause) REFERENCES loom_swarm.messages (run_id, id),
    FOREIGN KEY (run_id, sender) REFERENCES loom_swarm.members,
    FOREIGN KEY (run_id, recipient) REFERENCES loom_swarm.members,
    CHECK (sender <> recipient),
    CHECK (
        (cause IS NULL AND id COLLATE "C" ~ '^[[:alnum:]_.-]{1,64}$'
            AND document IS NOT NULL AND octet_length(document) <= 1048576
            AND words IS NULL AND bytes IS NULL)
        OR (cause IS NOT NULL AND id = cause || ':reply' AND position(':' IN cause) = 0
            AND document IS NULL AND words IS NOT NULL AND words >= 0
            AND bytes IS NOT NULL AND bytes >= words)
    )
);

-- 保存判定时的成员版本。复验旧代事件不依赖成员当前版本。
CREATE TABLE loom_swarm.events (
    run_id text NOT NULL REFERENCES loom_swarm.runs,
    seq bigint NOT NULL,
    outcome text NOT NULL,
    clock_ms bigint NOT NULL,
    actor text,
    generation bigint,
    revision bigint,
    message text,
    attempt jsonb,
    PRIMARY KEY (run_id, seq),
    FOREIGN KEY (run_id, actor) REFERENCES loom_swarm.members,
    FOREIGN KEY (run_id, message) REFERENCES loom_swarm.messages
);

-- 引用使用当前授权的事件号。撤销不删除历史事件，重授时取得另一引用号。
CREATE TABLE loom_swarm.artifact_access (
    run_id text NOT NULL,
    request text NOT NULL,
    reader text NOT NULL,
    generation bigint NOT NULL,
    reference bigint NOT NULL,
    PRIMARY KEY (run_id, request, reader),
    FOREIGN KEY (run_id, request) REFERENCES loom_swarm.messages,
    FOREIGN KEY (run_id, reader) REFERENCES loom_swarm.members,
    FOREIGN KEY (run_id, reference) REFERENCES loom_swarm.events,
    UNIQUE (run_id, reference)
);

-- 原文不会进入操作员报告。请求按 UTF-8 字节取摘要，结果按「词数/字节数」取摘要。
CREATE VIEW loom_swarm.envelopes AS
SELECT run_id, id, cause, sender, sender_generation, recipient, recipient_generation, state,
       due_ms, deadline_ms,
       encode(sha256(convert_to(coalesce(document, words::text || '/' || bytes::text), 'UTF8')), 'hex') AS digest,
       CASE WHEN cause IS NOT NULL AND state = 'consumed'
            THEN jsonb_build_object('words', words, 'bytes', bytes) END AS result
FROM loom_swarm.messages;

-- 直接从信箱判断可调度性，不向队列复制正文或私有状态。
CREATE UNIQUE INDEX one_pending_per_request ON loom_swarm.messages(run_id, (coalesce(cause, id)))
    WHERE state='ready';
CREATE INDEX pending_messages ON loom_swarm.messages(run_id, due_ms, id) WHERE state='ready';
CREATE VIEW loom_swarm.pending AS
SELECT x.run_id, x.id, x.due_ms,
       CASE WHEN x.recipient_generation <> b.generation THEN 'stale_recipient'
            WHEN x.sender_generation <> a.generation THEN 'stale_sender'
            WHEN x.due_ms > r.clock_ms THEN 'scheduled'
            WHEN b.availability = 'paused' THEN 'paused'
            ELSE 'ready' END AS disposition
FROM loom_swarm.messages x
JOIN loom_swarm.runs r ON x.run_id=r.run_id
JOIN loom_swarm.members a ON x.run_id=a.run_id AND x.sender=a.name
JOIN loom_swarm.members b ON x.run_id=b.run_id AND x.recipient=b.name
WHERE x.state='ready';

CREATE VIEW loom_swarm.snapshots AS
SELECT m.run_id, m.name, m.role, m.generation, m.revision, m.handled,
       CASE WHEN r.closed OR m.availability <> 'active' THEN ARRAY[]::text[]
            WHEN m.role = 'peer' THEN ARRAY['submit','receive','count','reply']
            WHEN m.role = 'coordinator' THEN ARRAY['submit','receive']
            ELSE ARRAY['count','reply'] END AS actions,
       CASE WHEN r.closed THEN 'closed'
            WHEN m.availability <> 'active' THEN m.availability
            WHEN EXISTS (
                SELECT FROM loom_swarm.pending p JOIN loom_swarm.messages x USING (run_id,id)
                 WHERE p.run_id=m.run_id AND x.recipient=m.name AND p.disposition='ready'
            ) THEN 'ready' WHEN EXISTS (
                SELECT FROM loom_swarm.messages x WHERE x.run_id=m.run_id AND x.state='ready'
                 AND ((x.sender=m.name AND x.sender_generation=m.generation AND x.cause IS NULL)
                   OR (x.recipient=m.name AND x.recipient_generation=m.generation AND x.cause IS NOT NULL))
            ) THEN 'waiting' ELSE 'idle' END AS phase
FROM loom_swarm.members m JOIN loom_swarm.runs r USING (run_id);

-- 申请本身和每次结算都只存一份。费用上限使用实验内定义的整数单位。
CREATE TABLE loom_swarm.actions (
    run_id text NOT NULL,
    id text NOT NULL CHECK (id COLLATE "C" ~ '^[[:alnum:]_.-]{1,64}$'),
    call_id text GENERATED ALWAYS AS (run_id || '/' || id) STORED,
    actor text NOT NULL,
    generation bigint NOT NULL CHECK (generation > 0),
    provider text NOT NULL CHECK (provider COLLATE "C" ~ '^[[:alnum:]_.-]{1,64}$'),
    scope text NOT NULL CHECK (scope COLLATE "C" ~ '^[[:alnum:]_.-]{1,64}$'),
    input text NOT NULL CHECK (octet_length(input) <= 65536),
    ceiling bigint NOT NULL CHECK (ceiling >= 0),
    state text NOT NULL DEFAULT 'proposed'
        CHECK (state IN ('proposed','reserved','claimed','dispatched','uncertain',
                         'settled','failed','revoked','cancelled')),
    version bigint NOT NULL DEFAULT 0 CHECK (version >= 0),
    reason text,
    receipt text CHECK (receipt COLLATE "C" ~ '^[[:alnum:]_.-]{1,128}$'),
    applied boolean,
    cost bigint CHECK (cost BETWEEN 0 AND ceiling),
    PRIMARY KEY (run_id, id),
    FOREIGN KEY (run_id, actor) REFERENCES loom_swarm.members,
    CHECK ((state IN ('dispatched','uncertain')) = (reason IS NOT NULL)),
    CHECK ((receipt IS NOT NULL) = (applied IS NOT NULL)),
    CHECK (receipt IS NULL OR state IN ('uncertain','settled','failed')),
    CHECK ((state IN ('settled','failed')) = (cost IS NOT NULL)),
    CHECK (cost IS NULL OR (receipt IS NOT NULL AND applied = (state='settled'))),
    CHECK (version > 0 OR state IN ('proposed','reserved','cancelled','revoked'))
);

CREATE VIEW loom_swarm.accounts AS
SELECT r.run_id, r.budget, balance.held, balance.spent,
       r.budget - balance.held - balance.spent AS available
FROM loom_swarm.runs r CROSS JOIN LATERAL (
    SELECT coalesce(sum(a.ceiling) FILTER (
               WHERE a.state IN ('reserved','claimed','dispatched','uncertain')), 0) AS held,
           coalesce(sum(a.cost), 0) AS spent
    FROM loom_swarm.actions a WHERE a.run_id=r.run_id
) balance;
