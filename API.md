# LifeCRM API Reference

## System Endpoints

### Health Check
```
GET /health
```
Returns HTTP 200 with "OK" status.

---

## Authentication

| Method | Endpoint | Auth | CSRF | Description |
|--------|----------|------|------|-------------|
| GET | `/login` | No | No | Login form |
| POST | `/login` | No | Yes | Submit login (username, password) |
| GET | `/register` | No | No | Registration form |
| POST | `/register` | No | Yes | Create account (username, password) |
| POST | `/logout` | Yes | Yes | Clear session |

---

## Dashboard

| Method | Endpoint | Auth | CSRF | Description |
|--------|----------|------|------|-------------|
| GET | `/` | Yes | No | Main dashboard |

---

## Contacts

| Method | Endpoint | Auth | CSRF | Description |
|--------|----------|------|------|-------------|
| GET | `/contacts` | Yes | No | List contacts |
| GET | `/contacts/new` | Yes | No | New contact form |
| POST | `/contacts` | Yes | Yes | Create contact |
| GET | `/contacts/:id` | Yes | No | View contact |
| GET | `/contacts/:id/edit` | Yes | No | Edit form |
| PUT | `/contacts/:id` | Yes | Yes | Update contact |
| DELETE | `/contacts/:id` | Yes | Yes | Delete contact |
| POST | `/contacts/:id/interactions` | Yes | Yes | Add interaction |

### Contact Fields
- `name` (required, max 255)
- `email` (optional, max 255)
- `phone` (optional, max 50)
- `company` (optional, max 255)
- `role` (optional, max 255)
- `notes` (optional, max 4000)

### Interaction Fields
- `type` (required): call, email, meeting, message, note
- `subject` (optional, max 255)
- `content` (optional, max 4000)
- `occurred_at` (optional, unix timestamp)

---

## Work / Projects

| Method | Endpoint | Auth | CSRF | Description |
|--------|----------|------|------|-------------|
| GET | `/work` | Yes | No | List projects |
| GET | `/work/new` | Yes | No | New project form |
| POST | `/work` | Yes | Yes | Create project |
| GET | `/work/:id` | Yes | No | View project |
| GET | `/work/:id/edit` | Yes | No | Edit form |
| PUT | `/work/:id` | Yes | Yes | Update project |
| DELETE | `/work/:id` | Yes | Yes | Archive project |
| GET | `/work/today` | Yes | No | Today's tasks |

### Tasks

| Method | Endpoint | Auth | CSRF | Description |
|--------|----------|------|------|-------------|
| POST | `/work/:id/tasks` | Yes | Yes | Add task |
| GET | `/work/tasks/:id/edit` | Yes | No | Edit task form |
| PUT | `/work/tasks/:id` | Yes | Yes | Update task |
| POST | `/work/tasks/:id/toggle` | Yes | Yes | Toggle done |
| DELETE | `/work/tasks/:id` | Yes | Yes | Delete task |

### Project Fields
- `name` (required, max 255)
- `description` (optional, max 4096)
- `priority` (optional, 0-5)
- `status`: active, paused, completed
- `due_at` (optional, ISO datetime)

### Task Fields
- `title` (required, max 255)
- `description` (optional, max 4096)
- `due_at` (optional, ISO datetime)

---

## Hobbies

| Method | Endpoint | Auth | CSRF | Description |
|--------|----------|------|------|-------------|
| GET | `/hobbies` | Yes | No | List hobbies |
| GET | `/hobbies/new` | Yes | No | New hobby form |
| POST | `/hobbies` | Yes | Yes | Create hobby |
| GET | `/hobbies/:id` | Yes | No | View hobby |
| GET | `/hobbies/:id/edit` | Yes | No | Edit form |
| PUT | `/hobbies/:id` | Yes | Yes | Update hobby |
| DELETE | `/hobbies/:id` | Yes | Yes | Delete hobby |
| POST | `/hobbies/:id/log` | Yes | Yes | Log activity |
| DELETE | `/hobbies/logs/:id` | Yes | Yes | Delete log |
| GET | `/hobbies/:id/stats` | Yes | No | View statistics |

### Hobby Fields
- `name` (required, max 255)
- `category` (optional, max 255)
- `notes` (optional, max 4000)

### Log Fields
- `duration` (optional, minutes)
- `notes` (optional, max 4000)

---

## Feeds / RSS

| Method | Endpoint | Auth | CSRF | Description |
|--------|----------|------|------|-------------|
| GET | `/feeds` | Yes | No | List feeds |
| GET | `/feeds/:id` | Yes | No | View feed items |
| GET | `/feeds/all` | Yes | No | All items |
| GET | `/feeds/starred` | Yes | No | Starred items |
| GET | `/feeds/subscribe` | Yes | No | Subscribe form |
| POST | `/feeds/subscribe` | Yes | Yes | Add feed (url) |
| DELETE | `/feeds/:id` | Yes | Yes | Unsubscribe |
| POST | `/feeds/:id/refresh` | Yes | Yes | Refresh feed |
| POST | `/feeds/:id/mark-all-read` | Yes | Yes | Mark all read |

### Feed Items

| Method | Endpoint | Auth | CSRF | Description |
|--------|----------|------|------|-------------|
| POST | `/feeds/items/:id/read` | Yes | Yes | Mark read |
| POST | `/feeds/items/:id/unread` | Yes | Yes | Mark unread |
| POST | `/feeds/items/:id/star` | Yes | Yes | Toggle star |

---

## Notes

- All POST/PUT/DELETE require `_csrf` token in form data
- HTMX requests (HX-Request header) return HTML fragments
- Rate limiting: 5 attempts on auth endpoints
- Status codes: 200, 201, 204, 400, 403, 404, 429, 500
