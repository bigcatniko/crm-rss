-- LifeCRM Database Schema
-- SQLite with INTEGER timestamps (Unix epoch seconds)

PRAGMA journal_mode = WAL;
PRAGMA synchronous = NORMAL;
PRAGMA foreign_keys = ON;

-- Schema version tracking
CREATE TABLE IF NOT EXISTS schema_version (
    version INTEGER PRIMARY KEY,
    applied_at INTEGER NOT NULL
);

INSERT OR IGNORE INTO schema_version (version, applied_at) VALUES (1, strftime('%s', 'now'));

-- Contacts: People in your life
CREATE TABLE IF NOT EXISTS contacts (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL,
    email TEXT,
    phone TEXT,
    company TEXT,
    role TEXT,
    notes TEXT,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now')),
    updated_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE INDEX IF NOT EXISTS idx_contacts_name ON contacts(name);
CREATE INDEX IF NOT EXISTS idx_contacts_email ON contacts(email) WHERE email IS NOT NULL;

-- Interactions: History with contacts
CREATE TABLE IF NOT EXISTS interactions (
    id INTEGER PRIMARY KEY,
    contact_id INTEGER NOT NULL REFERENCES contacts(id) ON DELETE CASCADE,
    type TEXT NOT NULL CHECK (type IN ('call', 'email', 'meeting', 'message', 'note')),
    subject TEXT,
    content TEXT,
    occurred_at INTEGER NOT NULL,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE INDEX IF NOT EXISTS idx_interactions_contact ON interactions(contact_id);
CREATE INDEX IF NOT EXISTS idx_interactions_date ON interactions(occurred_at DESC);

-- Contact tags for categorization
CREATE TABLE IF NOT EXISTS contact_tags (
    contact_id INTEGER NOT NULL REFERENCES contacts(id) ON DELETE CASCADE,
    tag TEXT NOT NULL,
    PRIMARY KEY (contact_id, tag)
);

CREATE INDEX IF NOT EXISTS idx_contact_tags_tag ON contact_tags(tag);

-- Projects: Work tracking
CREATE TABLE IF NOT EXISTS projects (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL,
    description TEXT,
    status TEXT NOT NULL DEFAULT 'active' CHECK (status IN ('active', 'paused', 'completed', 'archived')),
    priority INTEGER NOT NULL DEFAULT 0,
    due_at INTEGER,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now')),
    updated_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE INDEX IF NOT EXISTS idx_projects_status ON projects(status);
CREATE INDEX IF NOT EXISTS idx_projects_due ON projects(due_at) WHERE status = 'active';

-- Tasks: Items within projects
CREATE TABLE IF NOT EXISTS tasks (
    id INTEGER PRIMARY KEY,
    project_id INTEGER REFERENCES projects(id) ON DELETE CASCADE,
    title TEXT NOT NULL,
    description TEXT,
    done INTEGER NOT NULL DEFAULT 0,
    priority INTEGER NOT NULL DEFAULT 0,
    due_at INTEGER,
    completed_at INTEGER,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE INDEX IF NOT EXISTS idx_tasks_project ON tasks(project_id);
CREATE INDEX IF NOT EXISTS idx_tasks_pending ON tasks(due_at) WHERE done = 0;

-- Hobbies: Activity tracking
CREATE TABLE IF NOT EXISTS hobbies (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL,
    category TEXT,
    description TEXT,
    goal_minutes_weekly INTEGER,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE INDEX IF NOT EXISTS idx_hobbies_category ON hobbies(category);

-- Hobby logs: Time spent on hobbies
CREATE TABLE IF NOT EXISTS hobby_logs (
    id INTEGER PRIMARY KEY,
    hobby_id INTEGER NOT NULL REFERENCES hobbies(id) ON DELETE CASCADE,
    duration_minutes INTEGER NOT NULL,
    notes TEXT,
    logged_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE INDEX IF NOT EXISTS idx_hobby_logs_hobby ON hobby_logs(hobby_id);
CREATE INDEX IF NOT EXISTS idx_hobby_logs_date ON hobby_logs(logged_at DESC);

-- RSS Feeds
CREATE TABLE IF NOT EXISTS feeds (
    id INTEGER PRIMARY KEY,
    url TEXT NOT NULL UNIQUE,
    title TEXT,
    site_url TEXT,
    description TEXT,
    last_fetched_at INTEGER,
    last_error TEXT,
    fetch_interval_seconds INTEGER NOT NULL DEFAULT 3600,
    created_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now'))
);

CREATE INDEX IF NOT EXISTS idx_feeds_next_fetch ON feeds(last_fetched_at);

-- Feed items
CREATE TABLE IF NOT EXISTS feed_items (
    id INTEGER PRIMARY KEY,
    feed_id INTEGER NOT NULL REFERENCES feeds(id) ON DELETE CASCADE,
    guid TEXT NOT NULL,
    title TEXT,
    link TEXT,
    author TEXT,
    content TEXT,
    summary TEXT,
    published_at INTEGER,
    read INTEGER NOT NULL DEFAULT 0,
    starred INTEGER NOT NULL DEFAULT 0,
    fetched_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now')),
    UNIQUE(feed_id, guid)
);

CREATE INDEX IF NOT EXISTS idx_feed_items_feed ON feed_items(feed_id, published_at DESC);
CREATE INDEX IF NOT EXISTS idx_feed_items_unread ON feed_items(read, published_at DESC) WHERE read = 0;
CREATE INDEX IF NOT EXISTS idx_feed_items_starred ON feed_items(starred, published_at DESC) WHERE starred = 1;
CREATE INDEX IF NOT EXISTS idx_feed_items_cleanup ON feed_items(starred, fetched_at) WHERE starred = 0;

-- Feed categories/folders
CREATE TABLE IF NOT EXISTS feed_categories (
    id INTEGER PRIMARY KEY,
    name TEXT NOT NULL UNIQUE
);

CREATE TABLE IF NOT EXISTS feed_category_members (
    feed_id INTEGER NOT NULL REFERENCES feeds(id) ON DELETE CASCADE,
    category_id INTEGER NOT NULL REFERENCES feed_categories(id) ON DELETE CASCADE,
    PRIMARY KEY (feed_id, category_id)
);

-- Reading list: Saved articles from feeds or manual additions
CREATE TABLE IF NOT EXISTS reading_list (
    id INTEGER PRIMARY KEY,
    feed_item_id INTEGER REFERENCES feed_items(id) ON DELETE SET NULL,
    url TEXT NOT NULL,
    title TEXT,
    notes TEXT,
    read INTEGER NOT NULL DEFAULT 0,
    added_at INTEGER NOT NULL DEFAULT (strftime('%s', 'now')),
    read_at INTEGER
);

CREATE INDEX IF NOT EXISTS idx_reading_list_unread ON reading_list(read, added_at DESC) WHERE read = 0;
