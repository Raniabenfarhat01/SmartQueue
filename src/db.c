/* db.c - text-file persistence for users, services and tickets.
 *
 * File format (UTF-8, one record per line, fields separated by TAB; the
 * free-text field is always last and never contains TAB/CR/LF):
 *
 *   SQDB 1 <generation> <next_user_id> <next_service_id> <next_ticket_id>
 *   U <id> <role> <password_hash> <email>
 *   S <id> <owner_id> <average_duration> <last_number> <name>
 *   T <id> <service_id> <client_id> <number> <status> <created> <started> <ended>
 *
 * <generation> grows by one at every save: a handle compares it with the
 * generation it loaded to know whether its in-memory copy is stale.
 * Writers take "<file>.lock" (created exclusively), reload, apply the change,
 * write "<file>.tmp" and rename it over the file, then drop the lock. */
#include "db.h"

#include <ctype.h>
#include <pthread.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "compat.h"

#define DB_MAGIC        "SQDB"
#define DB_VERSION      1
#define DB_LINE         1024
#define LOCK_WAIT_MS    5000    /* give up after 5 s */
#define LOCK_STALE_S    15      /* a lock older than this was left by a crash */

struct Db {
    char *path, *tmp_path, *lock_path;
    pthread_mutex_t mutex;      /* recursive */
    int depth;                  /* db_lock nesting of the owning thread */

    unsigned long generation;   /* generation of the data in memory */
    int64_t next_user, next_service, next_ticket;

    User *users;       size_t n_users,    cap_users;
    Service *services; size_t n_services, cap_services;
    Ticket *tickets;   size_t n_tickets,  cap_tickets;
};

/* ------------------------------------------------------------------ */
/* dynamic arrays                                                     */

/* Grows *arr (elements of `size` bytes) so that one more fits. */
static int grow(void **arr, size_t *cap, size_t len, size_t size)
{
    void *tmp;
    size_t ncap;
    if (len < *cap) return 0;
    ncap = *cap ? *cap * 2 : 16;
    tmp = realloc(*arr, ncap * size);
    if (tmp == NULL) return -1;
    *arr = tmp;
    *cap = ncap;
    return 0;
}

static void clear_data(Db *db)
{
    db->n_users = db->n_services = db->n_tickets = 0;
    db->next_user = db->next_service = db->next_ticket = 1;
    db->generation = 0;
}

static void copy_str(char *dst, size_t cap, const char *src)
{
    size_t i;
    for (i = 0; i + 1 < cap && src[i]; i++) dst[i] = src[i];
    dst[i] = '\0';
}

/* ------------------------------------------------------------------ */
/* reading / writing the file                                         */

/* Splits `line` on TAB in place. Returns the number of fields. */
static int split(char *line, char **f, int max)
{
    int n = 0;
    char *p = line;
    while (n < max) {
        f[n++] = p;
        p = strchr(p, '\t');
        if (p == NULL) break;
        *p++ = '\0';
    }
    return n;
}

static int read_header(FILE *fp, unsigned long *gen, int64_t next[3])
{
    char line[DB_LINE], magic[8];
    int version;
    long long a = 1, b = 1, c = 1;
    unsigned long g = 0;

    if (fgets(line, sizeof(line), fp) == NULL) return -1;
    if (sscanf(line, "%7s %d %lu %lld %lld %lld", magic, &version, &g, &a, &b, &c) != 6)
        return -1;
    if (strcmp(magic, DB_MAGIC) != 0 || version != DB_VERSION) return -1;
    *gen = g;
    if (next) { next[0] = a; next[1] = b; next[2] = c; }
    return 0;
}

/* Generation recorded in the file, or 0 if it cannot be read. */
static unsigned long file_generation(const Db *db)
{
    FILE *fp = sq_fopen_read(db->path);
    unsigned long g = 0;
    if (fp == NULL) return 0;
    if (read_header(fp, &g, NULL) != 0) g = 0;
    fclose(fp);
    return g;
}

static int parse_record(Db *db, char *line)
{
    char *f[10];
    int n;
    size_t len = strlen(line);

    while (len > 0 && (line[len - 1] == '\n' || line[len - 1] == '\r')) line[--len] = '\0';
    if (len == 0) return 0;
    n = split(line, f, 10);

    if (strcmp(f[0], "U") == 0 && n == 5) {
        User *u;
        if (grow((void **)&db->users, &db->cap_users, db->n_users, sizeof(User))) return -1;
        u = &db->users[db->n_users++];
        memset(u, 0, sizeof(*u));
        u->id = strtoll(f[1], NULL, 10);
        copy_str(u->role, sizeof(u->role), f[2]);
        copy_str(u->password_hash, sizeof(u->password_hash), f[3]);
        copy_str(u->email, sizeof(u->email), f[4]);
    } else if (strcmp(f[0], "S") == 0 && n == 6) {
        Service *s;
        if (grow((void **)&db->services, &db->cap_services, db->n_services, sizeof(Service)))
            return -1;
        s = &db->services[db->n_services++];
        memset(s, 0, sizeof(*s));
        s->id = strtoll(f[1], NULL, 10);
        s->owner_id = strtoll(f[2], NULL, 10);
        s->average_duration = strtod(f[3], NULL);
        s->last_number = strtoll(f[4], NULL, 10);
        copy_str(s->name, sizeof(s->name), f[5]);
    } else if (strcmp(f[0], "T") == 0 && n == 9) {
        Ticket *t;
        if (grow((void **)&db->tickets, &db->cap_tickets, db->n_tickets, sizeof(Ticket)))
            return -1;
        t = &db->tickets[db->n_tickets++];
        t->id = strtoll(f[1], NULL, 10);
        t->service_id = strtoll(f[2], NULL, 10);
        t->client_id = strtoll(f[3], NULL, 10);
        t->number = strtoll(f[4], NULL, 10);
        t->status = ticket_status_parse(f[5]);
        t->created_at = strtoll(f[6], NULL, 10);
        t->started_at = strtoll(f[7], NULL, 10);
        t->ended_at = strtoll(f[8], NULL, 10);
        if (t->status == TS_INVALID) return -1;
    } else {
        return -1;
    }
    return 0;
}

/* Loads the whole file into memory. A missing file = empty data set; any
 * other read error keeps the data already in memory. */
static sq_err load(Db *db)
{
    FILE *fp;
    char line[DB_LINE];
    int64_t next[3];
    int lineno = 1;

    fp = sq_fopen_read(db->path);
    if (fp == NULL) {
        if (errno != ENOENT) return SQ_ERR_INTERNAL;
        clear_data(db);
        return SQ_OK;
    }
    clear_data(db);
    if (read_header(fp, &db->generation, next) != 0) {
        fprintf(stderr, "db: %s is not a SmartQueue data file\n", db->path);
        fclose(fp);
        return SQ_ERR_INTERNAL;
    }
    db->next_user = next[0];
    db->next_service = next[1];
    db->next_ticket = next[2];
    while (fgets(line, sizeof(line), fp) != NULL) {
        lineno++;
        if (parse_record(db, line) != 0) {
            fprintf(stderr, "db: %s:%d: bad record\n", db->path, lineno);
            fclose(fp);
            clear_data(db);
            return SQ_ERR_INTERNAL;
        }
    }
    fclose(fp);
    return SQ_OK;
}

/* Writes free text without TAB / CR / LF (they would break the format). */
static void put_text(FILE *fp, const char *s)
{
    for (; *s; s++) fputc((*s == '\t' || *s == '\r' || *s == '\n') ? ' ' : *s, fp);
}

/* Writes everything to the temporary file, then renames it (atomic). */
static sq_err save(Db *db)
{
    FILE *fp = fopen(db->tmp_path, "w");
    size_t i;
    int bad;

    if (fp == NULL) return SQ_ERR_INTERNAL;
    fprintf(fp, "%s %d %lu %lld %lld %lld\n", DB_MAGIC, DB_VERSION,
            db->generation + 1, (long long)db->next_user,
            (long long)db->next_service, (long long)db->next_ticket);
    for (i = 0; i < db->n_users; i++) {
        const User *u = &db->users[i];
        fprintf(fp, "U\t%lld\t%s\t%s\t", (long long)u->id, u->role, u->password_hash);
        put_text(fp, u->email);
        fputc('\n', fp);
    }
    for (i = 0; i < db->n_services; i++) {
        const Service *s = &db->services[i];
        fprintf(fp, "S\t%lld\t%lld\t%.17g\t%lld\t", (long long)s->id,
                (long long)s->owner_id, s->average_duration, (long long)s->last_number);
        put_text(fp, s->name);
        fputc('\n', fp);
    }
    for (i = 0; i < db->n_tickets; i++) {
        const Ticket *t = &db->tickets[i];
        fprintf(fp, "T\t%lld\t%lld\t%lld\t%lld\t%s\t%lld\t%lld\t%lld\n",
                (long long)t->id, (long long)t->service_id, (long long)t->client_id,
                (long long)t->number, ticket_status_str(t->status),
                (long long)t->created_at, (long long)t->started_at,
                (long long)t->ended_at);
    }
    bad = ferror(fp) != 0;
    if (fclose(fp) != 0) bad = 1;
    if (bad || sq_rename_replace(db->tmp_path, db->path) != 0) {
        remove(db->tmp_path);
        return SQ_ERR_INTERNAL;
    }
    db->generation++;
    return SQ_OK;
}

/* ------------------------------------------------------------------ */
/* locking                                                            */

static sq_err file_lock(Db *db)
{
    int waited = 0;
    int rc;
    while ((rc = sq_create_exclusive(db->lock_path)) != 0) {
        if (rc < 0) return SQ_ERR_INTERNAL;           /* folder not writable */
        if (sq_file_age(db->lock_path) > LOCK_STALE_S) {
            remove(db->lock_path);                    /* left by a crashed process */
            continue;
        }
        if (waited >= LOCK_WAIT_MS) {
            fprintf(stderr, "db: %s is locked\n", db->lock_path);
            return SQ_ERR_INTERNAL;
        }
        sq_sleep_ms(2);
        waited += 2;
    }
    return SQ_OK;
}

static void file_unlock(Db *db) { remove(db->lock_path); }

void db_lock(Db *db)
{
    pthread_mutex_lock(&db->mutex);
    if (db->depth++ == 0) (void)db_refresh(db);   /* outermost: see others' changes */
}

void db_unlock(Db *db)
{
    db->depth--;
    pthread_mutex_unlock(&db->mutex);
}

int db_refresh(Db *db)
{
    int reloaded = 0;
    unsigned long g;
    pthread_mutex_lock(&db->mutex);
    g = file_generation(db);
    if (g != 0 && g != db->generation)       /* 0 = unreadable: keep our copy */
        reloaded = load(db) == SQ_OK;
    pthread_mutex_unlock(&db->mutex);
    return reloaded;
}

/* Start of a change: mutex + lock file + up-to-date data. */
static sq_err write_begin(Db *db)
{
    unsigned long g;
    sq_err r;
    db_lock(db);
    r = file_lock(db);
    if (r != SQ_OK) { db_unlock(db); return r; }
    g = file_generation(db);
    if (g != 0 && g != db->generation && load(db) != SQ_OK) {
        file_unlock(db);
        db_unlock(db);
        return SQ_ERR_INTERNAL;
    }
    return SQ_OK;
}

/* End of a change: save on success, otherwise put memory back as on disk. */
static sq_err write_end(Db *db, sq_err r)
{
    if (r == SQ_OK) r = save(db);
    if (r != SQ_OK) (void)load(db);
    file_unlock(db);
    db_unlock(db);
    return r;
}

/* ------------------------------------------------------------------ */
/* open / close                                                       */

static char *concat(const char *a, const char *b)
{
    char *s = malloc(strlen(a) + strlen(b) + 1);
    if (s) { strcpy(s, a); strcat(s, b); }
    return s;
}

Db *db_open(const char *path)
{
    Db *db;
    pthread_mutexattr_t attr;
    FILE *probe;
    sq_err r;

    if (path == NULL || path[0] == '\0') return NULL;
    db = calloc(1, sizeof(*db));
    if (db == NULL) return NULL;
    db->path = concat(path, "");
    db->tmp_path = concat(path, ".tmp");
    db->lock_path = concat(path, ".lock");
    pthread_mutexattr_init(&attr);
    pthread_mutexattr_settype(&attr, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&db->mutex, &attr);
    pthread_mutexattr_destroy(&attr);
    clear_data(db);
    if (!db->path || !db->tmp_path || !db->lock_path) { db_close(db); return NULL; }

    /* create the file if needed (also checks that the folder is writable) */
    probe = fopen(path, "a");
    if (probe == NULL) {
        fprintf(stderr, "db: cannot open %s\n", path);
        db_close(db);
        return NULL;
    }
    fclose(probe);

    pthread_mutex_lock(&db->mutex);
    r = file_lock(db);
    if (r == SQ_OK) {
        probe = fopen(path, "r");
        if (probe != NULL && fgetc(probe) != EOF) {
            fclose(probe);
            r = load(db);                       /* existing data */
        } else {
            if (probe) fclose(probe);
            clear_data(db);
            r = save(db);                       /* brand new file */
        }
        file_unlock(db);
    }
    pthread_mutex_unlock(&db->mutex);
    if (r != SQ_OK) {
        db_close(db);
        return NULL;
    }
    return db;
}

void db_close(Db *db)
{
    if (db == NULL) return;
    free(db->users);
    free(db->services);
    free(db->tickets);
    free(db->path);
    free(db->tmp_path);
    free(db->lock_path);
    pthread_mutex_destroy(&db->mutex);
    free(db);
}

/* ------------------------------------------------------------------ */
/* lookups (callers hold the lock)                                    */

static User *find_user_email(Db *db, const char *email)
{
    size_t i;
    for (i = 0; i < db->n_users; i++)
        if (strcasecmp(db->users[i].email, email) == 0) return &db->users[i];
    return NULL;
}

static User *find_user(Db *db, int64_t id)
{
    size_t i;
    for (i = 0; i < db->n_users; i++)
        if (db->users[i].id == id) return &db->users[i];
    return NULL;
}

static Service *find_service(Db *db, int64_t id)
{
    size_t i;
    for (i = 0; i < db->n_services; i++)
        if (db->services[i].id == id) return &db->services[i];
    return NULL;
}

static Ticket *find_ticket(Db *db, int64_t id)
{
    size_t i;
    for (i = 0; i < db->n_tickets; i++)
        if (db->tickets[i].id == id) return &db->tickets[i];
    return NULL;
}

/* ------------------------------------------------------------------ */
/* users                                                              */

sq_err db_user_create(Db *db, const char *email, const char *hash,
                      const char *role, int64_t *id_out)
{
    User *u;
    sq_err r;

    if (email == NULL || hash == NULL || role == NULL) return SQ_ERR_BAD_REQUEST;
    if (strcmp(role, "client") != 0 && strcmp(role, "service") != 0)
        return SQ_ERR_CONFLICT;                      /* CHECK constraint */
    r = write_begin(db);
    if (r != SQ_OK) return r;
    if (find_user_email(db, email) != NULL) {
        r = SQ_ERR_CONFLICT;                         /* UNIQUE, case-insensitive */
    } else if (grow((void **)&db->users, &db->cap_users, db->n_users, sizeof(User))) {
        r = SQ_ERR_INTERNAL;
    } else {
        u = &db->users[db->n_users++];
        memset(u, 0, sizeof(*u));
        u->id = db->next_user++;
        copy_str(u->email, sizeof(u->email), email);
        copy_str(u->password_hash, sizeof(u->password_hash), hash);
        copy_str(u->role, sizeof(u->role), role);
        if (id_out) *id_out = u->id;
    }
    return write_end(db, r);
}

sq_err db_user_by_email(Db *db, const char *email, User *out)
{
    User *u;
    sq_err r = SQ_ERR_NOT_FOUND;
    if (email == NULL) return SQ_ERR_BAD_REQUEST;
    db_lock(db);
    u = find_user_email(db, email);
    if (u) { *out = *u; r = SQ_OK; }
    db_unlock(db);
    return r;
}

sq_err db_user_by_id(Db *db, int64_t id, User *out)
{
    User *u;
    sq_err r = SQ_ERR_NOT_FOUND;
    db_lock(db);
    u = find_user(db, id);
    if (u) { *out = *u; r = SQ_OK; }
    db_unlock(db);
    return r;
}

/* ------------------------------------------------------------------ */
/* services                                                           */

sq_err db_service_create(Db *db, int64_t owner_id, const char *name,
                         int64_t *id_out)
{
    Service *s;
    size_t i;
    sq_err r;

    if (name == NULL) return SQ_ERR_BAD_REQUEST;
    r = write_begin(db);
    if (r != SQ_OK) return r;
    if (find_user(db, owner_id) == NULL) r = SQ_ERR_CONFLICT;   /* foreign key */
    for (i = 0; r == SQ_OK && i < db->n_services; i++)
        if (db->services[i].owner_id == owner_id) r = SQ_ERR_CONFLICT;  /* UNIQUE */
    if (r == SQ_OK &&
        grow((void **)&db->services, &db->cap_services, db->n_services, sizeof(Service)))
        r = SQ_ERR_INTERNAL;
    if (r == SQ_OK) {
        s = &db->services[db->n_services++];
        memset(s, 0, sizeof(*s));
        s->id = db->next_service++;
        s->owner_id = owner_id;
        copy_str(s->name, sizeof(s->name), name);
        s->average_duration = SQ_DEFAULT_AVG;
        s->last_number = 0;
        if (id_out) *id_out = s->id;
    }
    return write_end(db, r);
}

sq_err db_service_rename(Db *db, int64_t id, const char *name)
{
    Service *s;
    sq_err r;
    if (name == NULL) return SQ_ERR_BAD_REQUEST;
    r = write_begin(db);
    if (r != SQ_OK) return r;
    s = find_service(db, id);
    if (s == NULL) r = SQ_ERR_NOT_FOUND;
    else copy_str(s->name, sizeof(s->name), name);
    return write_end(db, r);
}

sq_err db_service_get(Db *db, int64_t id, Service *out)
{
    Service *s;
    sq_err r = SQ_ERR_NOT_FOUND;
    db_lock(db);
    s = find_service(db, id);
    if (s) { *out = *s; out->waiting = 0; r = SQ_OK; }
    db_unlock(db);
    return r;
}

sq_err db_service_by_owner(Db *db, int64_t owner_id, Service *out)
{
    size_t i;
    sq_err r = SQ_ERR_NOT_FOUND;
    db_lock(db);
    for (i = 0; i < db->n_services; i++) {
        if (db->services[i].owner_id == owner_id) {
            *out = db->services[i];
            out->waiting = 0;
            r = SQ_OK;
            break;
        }
    }
    db_unlock(db);
    return r;
}

static int cmp_service_name(const void *a, const void *b)
{
    const Service *x = a, *y = b;
    int c = strcasecmp(x->name, y->name);
    if (c != 0) return c;
    return (x->id > y->id) - (x->id < y->id);
}

sq_err db_service_list(Db *db, Service **out, size_t *n)
{
    Service *arr;
    size_t i, k;

    *out = NULL;
    *n = 0;
    db_lock(db);
    arr = malloc((db->n_services ? db->n_services : 1) * sizeof(*arr));
    if (arr == NULL) { db_unlock(db); return SQ_ERR_INTERNAL; }
    for (i = 0; i < db->n_services; i++) {
        arr[i] = db->services[i];
        arr[i].waiting = 0;
        for (k = 0; k < db->n_tickets; k++)
            if (db->tickets[k].service_id == arr[i].id &&
                db->tickets[k].status == TS_WAITING)
                arr[i].waiting++;
    }
    *n = db->n_services;
    db_unlock(db);
    qsort(arr, *n, sizeof(*arr), cmp_service_name);
    *out = arr;
    return SQ_OK;
}

sq_err db_service_set_average(Db *db, int64_t id, double avg)
{
    Service *s;
    sq_err r = write_begin(db);
    if (r != SQ_OK) return r;
    s = find_service(db, id);
    if (s == NULL) r = SQ_ERR_NOT_FOUND;
    else s->average_duration = avg;
    return write_end(db, r);
}

/* ------------------------------------------------------------------ */
/* tickets                                                            */

sq_err db_ticket_create(Db *db, int64_t service_id, int64_t client_id,
                        int64_t now, Ticket *out)
{
    Service *s;
    Ticket *t;
    size_t i;
    sq_err r = write_begin(db);

    if (r != SQ_OK) return r;
    s = find_service(db, service_id);
    if (s == NULL) r = SQ_ERR_NOT_FOUND;
    else if (find_user(db, client_id) == NULL) r = SQ_ERR_CONFLICT;   /* foreign key */
    /* a client may hold only one active ticket per service */
    for (i = 0; r == SQ_OK && i < db->n_tickets; i++) {
        const Ticket *o = &db->tickets[i];
        if (o->service_id == service_id && o->client_id == client_id &&
            ticket_is_active(o->status))
            r = SQ_ERR_CONFLICT;
    }
    if (r == SQ_OK &&
        grow((void **)&db->tickets, &db->cap_tickets, db->n_tickets, sizeof(Ticket)))
        r = SQ_ERR_INTERNAL;
    if (r == SQ_OK) {
        /* next consecutive number, appended at the end of the queue */
        t = &db->tickets[db->n_tickets++];
        memset(t, 0, sizeof(*t));
        t->id = db->next_ticket++;
        t->service_id = service_id;
        t->client_id = client_id;
        t->number = ++s->last_number;
        t->status = TS_WAITING;
        t->created_at = now;
        if (out) *out = *t;
    }
    return write_end(db, r);
}

sq_err db_ticket_get(Db *db, int64_t id, Ticket *out)
{
    Ticket *t;
    sq_err r = SQ_ERR_NOT_FOUND;
    db_lock(db);
    t = find_ticket(db, id);
    if (t) { *out = *t; r = SQ_OK; }
    db_unlock(db);
    return r;
}

typedef int (*ticket_filter)(const Ticket *t, int64_t key);

static int f_active(const Ticket *t, int64_t sid)
{ return t->service_id == sid && ticket_is_active(t->status); }
static int f_history(const Ticket *t, int64_t sid)
{ return t->service_id == sid && !ticket_is_active(t->status); }
static int f_service(const Ticket *t, int64_t sid)
{ return t->service_id == sid; }
static int f_client(const Ticket *t, int64_t cid)
{ return t->client_id == cid && ticket_is_active(t->status); }

static int cmp_number(const void *a, const void *b)
{
    const Ticket *x = a, *y = b;
    return (x->number > y->number) - (x->number < y->number);
}

static int cmp_id(const void *a, const void *b)
{
    const Ticket *x = a, *y = b;
    return (x->id > y->id) - (x->id < y->id);
}

/* most recent first: COALESCE(ended_at, created_at) DESC, id DESC */
static int cmp_recent(const void *a, const void *b)
{
    const Ticket *x = a, *y = b;
    int64_t tx = x->ended_at ? x->ended_at : x->created_at;
    int64_t ty = y->ended_at ? y->ended_at : y->created_at;
    if (tx != ty) return (tx < ty) - (tx > ty);
    return (x->id < y->id) - (x->id > y->id);
}

static sq_err ticket_list(Db *db, ticket_filter keep, int64_t key,
                          int (*cmp)(const void *, const void *), long limit,
                          Ticket **out, size_t *n)
{
    Ticket *arr;
    size_t i, len = 0;

    *out = NULL;
    *n = 0;
    db_lock(db);
    arr = malloc((db->n_tickets ? db->n_tickets : 1) * sizeof(*arr));
    if (arr == NULL) { db_unlock(db); return SQ_ERR_INTERNAL; }
    for (i = 0; i < db->n_tickets; i++)
        if (keep(&db->tickets[i], key)) arr[len++] = db->tickets[i];
    db_unlock(db);
    qsort(arr, len, sizeof(*arr), cmp);
    if (limit >= 0 && len > (size_t)limit) len = (size_t)limit;
    *out = arr;
    *n = len;
    return SQ_OK;
}

sq_err db_tickets_active(Db *db, int64_t service_id, Ticket **out, size_t *n)
{
    return ticket_list(db, f_active, service_id, cmp_number, -1, out, n);
}

sq_err db_tickets_history(Db *db, int64_t service_id, int limit,
                          Ticket **out, size_t *n)
{
    return ticket_list(db, f_history, service_id, cmp_recent, limit, out, n);
}

sq_err db_tickets_all(Db *db, int64_t service_id, Ticket **out, size_t *n)
{
    return ticket_list(db, f_service, service_id, cmp_number, -1, out, n);
}

sq_err db_tickets_of_client(Db *db, int64_t client_id, Ticket **out, size_t *n)
{
    return ticket_list(db, f_client, client_id, cmp_id, -1, out, n);
}

sq_err db_ticket_set_status(Db *db, int64_t id, ticket_status from,
                            ticket_status to, int64_t started_at,
                            int64_t ended_at)
{
    Ticket *t;
    sq_err r = write_begin(db);
    if (r != SQ_OK) return r;
    t = find_ticket(db, id);
    if (t == NULL || t->status != from) {
        r = SQ_ERR_CONFLICT;          /* changed meanwhile (other window) */
    } else {
        t->status = to;
        if (started_at > 0) t->started_at = started_at;
        if (ended_at > 0) t->ended_at = ended_at;
    }
    return write_end(db, r);
}

sq_err db_count_done(Db *db, int64_t service_id, long *count)
{
    size_t i;
    long c = 0;
    db_lock(db);
    for (i = 0; i < db->n_tickets; i++)
        if (db->tickets[i].service_id == service_id && db->tickets[i].status == TS_DONE)
            c++;
    db_unlock(db);
    *count = c;
    return SQ_OK;
}
