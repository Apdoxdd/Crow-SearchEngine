CREATE TABLE IF NOT EXISTS hosts (
	id INTEGER PRIMARY KEY,
	host TEXT NOT NULL UNIQUE,

	-- unix MILLISECONDS: no url of this host may be handed to the crawler before this time
	-- 0 = no wait. milliseconds on purpose: with whole seconds a "1 s delay" can really
	-- be anything from 0 to 1 s
	nextAllowedAt INTEGER NOT NULL DEFAULT 0
);

CREATE TABLE IF NOT EXISTS frontier (
	id INTEGER PRIMARY KEY,
	url TEXT NOT NULL UNIQUE,

	frequency INTEGER NOT NULL DEFAULT 1
		CHECK (frequency >= 1),

	isCrawled INTEGER NOT NULL DEFAULT 0
		CHECK (isCrawled IN (0, 1)),

	isIndexed INTEGER NOT NULL DEFAULT 0
		CHECK (isIndexed IN (0, 1)),
	failCount INTEGER NOT NULL DEFAULT 0,

	-- unix seconds: the url must not be handed to the crawler before this time
	-- 0 = no wait. set by a failed crawl, reset to 0 by a successful one
	retryAfter INTEGER NOT NULL DEFAULT 0,

	-- the host of this url. null only for rows inserted by hand (tests), never by our code
	host_id INTEGER REFERENCES hosts(id),

	html BLOB,
	contentHash BLOB

	);
CREATE TABLE IF NOT EXISTS page_links(
	source_id INTEGER NOT NULL,
	target_id INTEGER NOT NULL,

	PRIMARY KEY(source_id, target_id),

	FOREIGN KEY (source_id) REFERENCES frontier(id) ON DELETE CASCADE,
	FOREIGN KEY (target_id) REFERENCES frontier(id) ON DELETE CASCADE 
	) WITHOUT ROWID;

CREATE TABLE IF NOT EXISTS pages (
	id INTEGER PRIMARY KEY
		REFERENCES frontier(id) ON DELETE CASCADE,
	url TEXT NOT NULL,

	title TEXT NOT NULL DEFAULT '',

	token_count INTEGER NOT NULL DEFAULT 0
		CHECK (token_count >= 0),

	pageRank REAL,

	l2_norm REAL,


	content TEXT NOT NULL
);

CREATE INDEX IF NOT EXISTS idx_page_links_target
ON page_links(target_id);

CREATE UNIQUE INDEX IF NOT EXISTS idx_frontier_contenthash
ON frontier(contentHash);

-- the crawl queue: best urls first, and only the ones whose wait is over.
-- id is listed explicitly before retryAfter so the index already yields
-- "frequency DESC, id" (the query's ORDER BY) and retryAfter is checked
-- inside the index without reading the table row
CREATE INDEX IF NOT EXISTS idx_frontier_queue
ON frontier(frequency DESC, id, retryAfter) WHERE isCrawled = 0;

CREATE INDEX IF NOT EXISTS idx_frontier_index_queue
ON frontier(id) WHERE isCrawled = 1 AND isIndexed = 0;
-- the best waiting url of ONE host. retryAfter is the last column so the wait of a
-- url is checked inside the index, same trick as idx_frontier_queue
CREATE INDEX IF NOT EXISTS idx_frontier_host_queue
ON frontier(host_id, frequency DESC, id, retryAfter) WHERE isCrawled = 0;

-- finds the hosts whose wait is over
CREATE INDEX IF NOT EXISTS idx_hosts_next
ON hosts(nextAllowedAt);

CREATE TABLE IF NOT EXISTS tokens (
	id INTEGER PRIMARY KEY,
	term TEXT NOT NULL UNIQUE
);

CREATE TABLE IF NOT EXISTS postings (
	token_id INTEGER NOT NULL
		REFERENCES tokens(id),
	page_id INTEGER NOT NULL
		REFERENCES pages(id) ON DELETE CASCADE,

	weight REAL NOT NULL
		CHECK (weight >= 0),

	title_count INTEGER NOT NULL DEFAULT 0
		CHECK (title_count >= 0),
	h1_count INTEGER NOT NULL DEFAULT 0
		CHECK (h1_count >= 0),
	h2_count INTEGER NOT NULL DEFAULT 0
		CHECK (h2_count >= 0),

	word_positions TEXT NOT NULL,
	char_positions TEXT NOT NULL,

	PRIMARY KEY (token_id, page_id)
) WITHOUT ROWID;

CREATE INDEX IF NOT EXISTS idx_postings_page
ON postings(page_id);




