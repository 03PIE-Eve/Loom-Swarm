-- 独立研究库的首版模式。运行号必须进入每个成员、消息和事件的关联键。
CREATE SCHEMA loom_swarm;
CREATE VIEW loom_swarm.schema_version AS SELECT 2 AS version;

CREATE TABLE loom_swarm.runs (
    run_id text PRIMARY KEY CHECK (run_id COLLATE "C" ~ '^[[:alnum:]_.-]{1,64}$'),
    seed bigint NOT NULL,
    cursor bigint NOT NULL DEFAULT 0
);

CREATE TABLE loom_swarm.members (
    run_id text NOT NULL REFERENCES loom_swarm.runs,
    name text NOT NULL CHECK (name COLLATE "C" ~ '^[[:alnum:]_.-]{1,64}$'),
    role text NOT NULL CHECK (role IN ('coordinator','counter')),
    generation bigint NOT NULL DEFAULT 1,
    revision bigint NOT NULL DEFAULT 0,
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
    state text NOT NULL DEFAULT 'ready' CHECK (state IN ('ready','consumed','rejected')),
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
       encode(sha256(convert_to(coalesce(document, words::text || '/' || bytes::text), 'UTF8')), 'hex') AS digest,
       CASE WHEN cause IS NOT NULL AND state = 'consumed'
            THEN jsonb_build_object('words', words, 'bytes', bytes) END AS result
FROM loom_swarm.messages;

CREATE VIEW loom_swarm.snapshots AS
SELECT m.run_id, m.name, m.role, m.generation, m.revision, m.handled,
       CASE WHEN m.role = 'coordinator' THEN ARRAY['submit','receive']
            ELSE ARRAY['count','reply'] END AS actions,
       CASE WHEN EXISTS (
           SELECT FROM loom_swarm.messages x WHERE x.run_id = m.run_id AND x.recipient = m.name
             AND x.recipient_generation = m.generation AND x.state = 'ready'
       ) THEN 'ready' WHEN EXISTS (
           SELECT FROM loom_swarm.messages x WHERE x.run_id = m.run_id AND x.sender = m.name
             AND x.sender_generation = m.generation AND x.state = 'ready' AND x.cause IS NULL
       ) THEN 'waiting' ELSE 'idle' END AS phase
FROM loom_swarm.members m;
