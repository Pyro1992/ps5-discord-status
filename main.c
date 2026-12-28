/* PS5 Discord Status: shows the running game on Discord, straight from the console.
   Signs in with Discord's OAuth2 device flow (presence scope only), never with a user token. GPL-3.0-or-later, see LICENSE. */
#include <arpa/inet.h>
#include <curl/curl.h>
#include <errno.h>
#include <fcntl.h>
#include <jansson.h>
#include <netinet/in.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdarg.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <time.h>
#include <unistd.h>
#include "qrcodegen.h"
#ifdef __PROSPERO__
#include <sys/sysctl.h>
#include <sys/syscall.h>
#endif

#define VERSION "0.2.0"
/* Discord app of llsc12/SwitchRPC (public client with the Social SDK enabled). */
#define CLIENT_ID "1249119754522857616"
#ifndef API
#define API "https://gaming-sdk.com/api/v9"
#endif
#ifndef DIR_DATA
#define DIR_DATA "/data/discord-status"
#endif
#ifndef PORT
#define PORT 8643
#endif
#ifndef REFRESH_S
#define REFRESH_S (15 * 60)
#endif
#define F_LOGIN DIR_DATA "/login.json"
#define F_SESSION DIR_DATA "/session.txt"
#define F_COVERS DIR_DATA "/covers.ini"
#define F_CACHE DIR_DATA "/covers_cache.json"
#define F_NO_LOOKUP DIR_DATA "/no-store-lookup"
#ifndef STORE
#define STORE "https://store.playstation.com"
#endif
#ifndef IMAGES
#define IMAGES "https://image.api.playstation.com/"
#endif
/* Playden (PC games): one title FAKE78xxx per game, see github.com/leolobato/playden-ps5 */
#ifndef HOMEBREW
#ifdef __PROSPERO__
#define HOMEBREW "/data/homebrew"
#else
#define HOMEBREW DIR_DATA "/homebrew"
#endif
#endif
#ifndef STEAM_CDN
#define STEAM_CDN "https://cdn.cloudflare.steamstatic.com"
#endif
#ifndef STEAM_STORE
#define STEAM_STORE "https://store.steampowered.com"
#endif
#define REPO "https://raw.githubusercontent.com/Pyro1992/ps5-discord-status/main"
#define DEFAULT_COVER REPO "/assets/game.png"
#ifndef LIST
#define LIST REPO "/covers.ini"
#endif
#define F_LOG DIR_DATA "/log.txt"

extern const char ca_pem[], ca_pem_end[], page_html[], page_html_end[], covers_ini[];

enum { OUT, WAITING, IN };
/* Shared with the web thread, guarded by mu. */
static pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
static int s_state = OUT, s_live, w_login, w_logout;
static char s_url[256], s_code[32], s_game[256], s_err[160];
static volatile sig_atomic_t g_quit;

/* Worker only. */
static char access_tok[2048], refresh_tok[2048], session_tok[4096];
static int64_t access_exp;
static int64_t clock_off; /* Discord time - console time */
static long retry_after;

static void logf_(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
static void logf_(const char *fmt, ...) {
  static pthread_mutex_t lm = PTHREAD_MUTEX_INITIALIZER;
  char m[600], ts[32];
  va_list a;
  va_start(a, fmt);
  vsnprintf(m, sizeof m, fmt, a);
  va_end(a);
  time_t t = time(NULL);
  struct tm tm;
  gmtime_r(&t, &tm);
  strftime(ts, sizeof ts, "%Y-%m-%d %H:%M:%SZ", &tm);
  pthread_mutex_lock(&lm);
  FILE *f = fopen(F_LOG, "a");
  if (f) {
    fprintf(f, "%s %s\n", ts, m);
    fclose(f);
  }
  printf("%s\n", m);
  fflush(stdout);
  pthread_mutex_unlock(&lm);
}

#ifdef __PROSPERO__
typedef struct {
  char useless[45];
  char message[3075];
} notify_t;
int sceKernelSendNotificationRequest(int, notify_t *, size_t, int);
int sceKernelGetAppInfo(pid_t, void *);
#endif
static void notify(const char *msg) {
#ifdef __PROSPERO__
  static notify_t r;
  memset(&r, 0, sizeof r);
  snprintf(r.message, sizeof r.message, "%s", msg);
  sceKernelSendNotificationRequest(0, &r, sizeof r, 0);
#endif
  logf_("notice: %s", msg);
}

static void set_err(const char *e) {
  pthread_mutex_lock(&mu);
  snprintf(s_err, sizeof s_err, "%s", e);
  pthread_mutex_unlock(&mu);
}
static void set_state(int st) {
  pthread_mutex_lock(&mu);
  s_state = st;
  pthread_mutex_unlock(&mu);
}

/* ---- files ---- */
static int write_private(const char *path, const char *data) {
  char tmp[256];
  snprintf(tmp, sizeof tmp, "%s.tmp", path);
  int fd = open(tmp, O_WRONLY | O_CREAT | O_TRUNC, 0600);
  if (fd < 0)
    return -1;
  size_t n = strlen(data);
  int ok = write(fd, data, n) == (ssize_t)n && fsync(fd) == 0;
  close(fd);
  if (!ok || rename(tmp, path) != 0) {
    unlink(tmp);
    return -1;
  }
  return 0;
}
static void save_login(void) {
  json_t *j = json_pack("{s:s,s:s,s:I}", "access", access_tok, "refresh", refresh_tok, "expires", (json_int_t)access_exp);
  char *s = json_dumps(j, 0);
  if (!s || write_private(F_LOGIN, s) != 0)
    logf_("cannot save the login: errno %d", errno);
  free(s);
  json_decref(j);
}
static void load_files(void) {
  json_t *j = json_load_file(F_LOGIN, 0, NULL);
  const char *a, *r;
  json_int_t e;
  if (j && json_unpack(j, "{s:s,s:s,s:I}", "access", &a, "refresh", &r, "expires", &e) == 0) {
    snprintf(access_tok, sizeof access_tok, "%s", a);
    snprintf(refresh_tok, sizeof refresh_tok, "%s", r);
    access_exp = e;
  }
  json_decref(j);
  FILE *f = fopen(F_SESSION, "r");
  if (f) {
    if (fgets(session_tok, sizeof session_tok, f))
      session_tok[strcspn(session_tok, "\r\n")] = 0;
    fclose(f);
  }
}
static void forget_login(void) {
  access_tok[0] = refresh_tok[0] = 0;
  access_exp = 0;
  unlink(F_LOGIN);
  set_state(OUT);
}
static void set_session(const char *t) {
  snprintf(session_tok, sizeof session_tok, "%s", t);
  if (*t)
    write_private(F_SESSION, t);
  else
    unlink(F_SESSION);
}

/* ---- HTTPS ---- */
typedef struct {
  char *p;
  size_t n;
} buf_t;
static size_t on_body(char *d, size_t s, size_t n, void *u) {
  buf_t *b = u;
  n *= s;
  if (b->n + n > 8 << 20)
    return 0;
  char *q = realloc(b->p, b->n + n + 1);
  if (!q)
    return 0;
  b->p = q;
  memcpy(q + b->n, d, n);
  b->n += n;
  q[b->n] = 0;
  return n;
}
static size_t on_header(char *d, size_t s, size_t n, void *u) {
  (void)u;
  n *= s;
  char v[64];
  if (n > 5 && !strncasecmp(d, "date:", 5) && n - 5 < sizeof v) {
    memcpy(v, d + 5, n - 5);
    v[n - 5] = 0;
    time_t t = curl_getdate(v, NULL);
    if (t > 0)
      clock_off = (int64_t)t - (int64_t)time(NULL);
  }
  return n;
}
/* POST. Returns the HTTP code, 0 if Discord was not reached. */
static long api(const char *path, int json, const char *body, json_t **out) {
  char url[256], auth[2100];
  buf_t b = {0};
  long code = 0;
  struct curl_slist *h = NULL;
  CURL *c = curl_easy_init();
  if (out)
    *out = NULL;
  if (!c)
    return 0;
  snprintf(url, sizeof url, API "%s", path);
  h = curl_slist_append(h, json ? "Content-Type: application/json" : "Content-Type: application/x-www-form-urlencoded");
  if (json) {
    snprintf(auth, sizeof auth, "Authorization: Bearer %s", access_tok);
    h = curl_slist_append(h, auth);
  }
  struct curl_blob ca = {(void *)ca_pem, (size_t)(ca_pem_end - ca_pem), CURL_BLOB_NOCOPY};
  curl_easy_setopt(c, CURLOPT_URL, url);
  curl_easy_setopt(c, CURLOPT_HTTPHEADER, h);
  curl_easy_setopt(c, CURLOPT_POSTFIELDS, body);
  curl_easy_setopt(c, CURLOPT_USERAGENT, "PS5DiscordStatus/" VERSION);
  curl_easy_setopt(c, CURLOPT_CAINFO_BLOB, &ca);
  curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 8L);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
  curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
  curl_easy_setopt(c, CURLOPT_WRITEDATA, &b);
  curl_easy_setopt(c, CURLOPT_HEADERFUNCTION, on_header);
  CURLcode r = curl_easy_perform(c);
  retry_after = 0;
  if (r != CURLE_OK) {
    logf_("%s: %s", path, curl_easy_strerror(r));
  } else {
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
    curl_off_t ra = 0;
    curl_easy_getinfo(c, CURLINFO_RETRY_AFTER, &ra);
    retry_after = (long)ra;
    json_t *j = b.p ? json_loads(b.p, 0, NULL) : NULL;
    if (code >= 400) {
      const char *m = json_string_value(json_object_get(j, "error"));
      if (!m)
        m = json_string_value(json_object_get(j, "message"));
      if (!m || strcmp(m, "authorization_pending"))
        logf_("%s: HTTP %ld %s", path, code, m ? m : "");
    }
    if (out)
      *out = j;
    else
      json_decref(j);
  }
  curl_slist_free_all(h);
  curl_easy_cleanup(c);
  free(b.p);
  return code;
}

/* Public web request without any login. Returns the HTTP code, 0 if there was no answer. */
static long fetch(const char *url, buf_t *b) {
  long code = 0;
  CURL *c = curl_easy_init();
  if (!c)
    return 0;
  struct curl_blob ca = {(void *)ca_pem, (size_t)(ca_pem_end - ca_pem), CURL_BLOB_NOCOPY};
  curl_easy_setopt(c, CURLOPT_URL, url);
  curl_easy_setopt(c, CURLOPT_USERAGENT, "PS5DiscordStatus/" VERSION);
  curl_easy_setopt(c, CURLOPT_CAINFO_BLOB, &ca);
  curl_easy_setopt(c, CURLOPT_NOSIGNAL, 1L);
  curl_easy_setopt(c, CURLOPT_FOLLOWLOCATION, 1L);
  curl_easy_setopt(c, CURLOPT_MAXREDIRS, 4L);
  curl_easy_setopt(c, CURLOPT_CONNECTTIMEOUT, 5L);
  curl_easy_setopt(c, CURLOPT_TIMEOUT, 15L);
  if (b) {
    curl_easy_setopt(c, CURLOPT_ACCEPT_ENCODING, "");
    curl_easy_setopt(c, CURLOPT_WRITEFUNCTION, on_body);
    curl_easy_setopt(c, CURLOPT_WRITEDATA, b);
  } else {
    curl_easy_setopt(c, CURLOPT_NOBODY, 1L);
  }
  CURLcode r = curl_easy_perform(c);
  if (r == CURLE_OK)
    curl_easy_getinfo(c, CURLINFO_RESPONSE_CODE, &code);
  else
    logf_("cover lookup: %s", curl_easy_strerror(r));
  curl_easy_cleanup(c);
  return code;
}

/* ---- login ---- */
static int take_tokens(json_t *j) {
  const char *a = json_string_value(json_object_get(j, "access_token"));
  const char *r = json_string_value(json_object_get(j, "refresh_token"));
  if (!a || !r || strlen(a) >= sizeof access_tok || strlen(r) >= sizeof refresh_tok)
    return 0;
  strcpy(access_tok, a);
  strcpy(refresh_tok, r);
  access_exp = (int64_t)time(NULL) + json_integer_value(json_object_get(j, "expires_in"));
  save_login();
  return 1;
}
/* A rejected login is dropped at once instead of being sent again and again. */
static int ensure_token(int force) {
  if (!refresh_tok[0])
    return 0;
  if (!force && access_tok[0] && (int64_t)time(NULL) < access_exp - 300)
    return 1;
  char body[2300];
  json_t *j;
  char *e = curl_easy_escape(NULL, refresh_tok, 0);
  snprintf(body, sizeof body, "grant_type=refresh_token&client_id=" CLIENT_ID "&refresh_token=%s", e ? e : "");
  curl_free(e);
  long code = api("/oauth2/token", 0, body, &j);
  int ok = code == 200 && take_tokens(j);
  json_decref(j);
  if (code == 400 || code == 401) {
    forget_login();
    set_err("Discord: login expired / Anmeldung abgelaufen");
    notify("Discord Status: login expired / Anmeldung abgelaufen");
  }
  return ok;
}
static long api_auth(const char *path, const char *body, json_t **out) {
  if (out)
    *out = NULL;
  if (!ensure_token(0))
    return 0;
  long code = api(path, 1, body, out);
  if (code == 401) {
    if (out)
      json_decref(*out), *out = NULL;
    if (!ensure_token(1))
      return 0;
    code = api(path, 1, body, out);
    if (code == 401) {
      forget_login();
      set_err("Discord: login rejected / Anmeldung abgelehnt");
    }
  }
  return code;
}

static char dev_code[256];
static int64_t dev_next, dev_end;
static int dev_wait;
static void login_start(void) {
  json_t *j;
  const char *d, *u, *v;
  int exp = 300, iv = 5;
  long code = api("/oauth2/device/authorize", 0, "client_id=" CLIENT_ID "&scope=sdk.social_layer_presence", &j);
  if (code == 200 && json_unpack(j, "{s:s,s:s,s:s,s?i,s?i}", "device_code", &d, "user_code", &u,
                                 "verification_uri_complete", &v, "expires_in", &exp, "interval", &iv) == 0) {
    snprintf(dev_code, sizeof dev_code, "%s", d);
    dev_wait = (iv < 5 ? 5 : iv) + 1; /* time() has whole seconds */
#ifdef FAST
    dev_wait = 1;
#endif
    dev_next = time(NULL) + dev_wait;
    dev_end = time(NULL) + exp;
    pthread_mutex_lock(&mu);
    snprintf(s_url, sizeof s_url, "%s", v);
    snprintf(s_code, sizeof s_code, "%s", u);
    s_err[0] = 0;
    s_state = WAITING;
    pthread_mutex_unlock(&mu);
    logf_("sign-in started");
  } else {
    char m[100];
    snprintf(m, sizeof m, code ? "Discord: HTTP %ld" : "Discord: no connection / keine Verbindung", code);
    set_err(m);
  }
  json_decref(j);
}
static void login_poll(void) {
  char body[600];
  json_t *j;
  if (time(NULL) < dev_next)
    return;
  dev_next = time(NULL) + dev_wait;
  char *e = curl_easy_escape(NULL, dev_code, 0);
  snprintf(body, sizeof body, "grant_type=urn%%3Aietf%%3Aparams%%3Aoauth%%3Agrant-type%%3Adevice_code&client_id=" CLIENT_ID "&device_code=%s", e ? e : "");
  curl_free(e);
  long code = api("/oauth2/token", 0, body, &j);
  const char *er = json_string_value(json_object_get(j, "error"));
  if (code == 200 && take_tokens(j)) {
    set_state(IN);
    set_err("");
    notify("Discord Status: OK");
  } else if (er && !strcmp(er, "slow_down")) {
    dev_wait += 5;
  } else if (code == 429) {
    dev_next = time(NULL) + (retry_after > dev_wait ? retry_after : dev_wait);
  } else if (time(NULL) > dev_end || (code >= 400 && code < 500 && !(er && !strcmp(er, "authorization_pending")))) {
    set_state(OUT);
    set_err(er && !strcmp(er, "access_denied") ? "Discord: denied / abgelehnt" : "Discord: code expired / Code abgelaufen");
  }
  json_decref(j);
}

/* ---- games ---- */
typedef struct {
  char tid[10], name[128];
  char region;     /* first letter of the content ID: E, U, J, H ... */
  char concept[16]; /* store page */
  char cover[400];  /* set by find_cover() */
  int skip;
  int playden;     /* PC game started by Playden */
  char steam[12];  /* its Steam app ID, empty for other stores and imported games */
} game_t;

/* Playden's games. Its launcher is FAKE77031, which is not a game. */
static int is_playden(const char *p) {
  return !memcmp(p, "FAKE78", 6) && strspn(p + 6, "0123456789") == 3 && p[9] == 0;
}
static int is_tid(const char *p) {
  if (is_playden(p))
    return 1;
  if (memcmp(p, "PPSA", 4) && memcmp(p, "CUSA", 4))
    return 0;
  for (int i = 4; i < 9; i++)
    if (p[i] < '0' || p[i] > '9')
      return 0;
  return p[9] == 0;
}
static void find_game(char tid[10]) {
  tid[0] = 0;
#ifdef __PROSPERO__
  int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
  size_t n = 0;
  if (sysctl(mib, 4, NULL, &n, NULL, 0) != 0 || !n)
    return;
  n += 8192;
  char *b = malloc(n);
  if (b && sysctl(mib, 4, b, &n, NULL, 0) == 0) {
    for (size_t o = 0; o + 80 <= n && !tid[0];) {
      int size, pid;
      memcpy(&size, b + o, 4);
      memcpy(&pid, b + o + 72, 4);
      if (size <= 0 || (size_t)size > n - o)
        break;
      char info[128] = {0};
      if (pid > 1 && sceKernelGetAppInfo(pid, info) == 0)
        for (int k = 0; k + 10 <= 96; k++)
          if (is_tid(info + k)) {
            memcpy(tid, info + k, 10);
            break;
          }
      o += (size_t)size;
    }
  }
  free(b);
#else
  FILE *f = fopen(DIR_DATA "/fake_game", "r");
  if (f) {
    if (fread(tid, 1, 9, f) != 9 || (tid[9] = 0, !is_tid(tid)))
      tid[0] = 0;
    fclose(f);
  }
#endif
}

static const char *const meta_dirs[] = {
#ifdef __PROSPERO__
    "/user/appmeta", "/system_data/priv/appmeta", "/user/appmeta/external"
#else
    DIR_DATA "/appmeta"
#endif
};
static uint32_t rd(const unsigned char *p, int n) {
  uint32_t v = 0;
  while (n--)
    v = v << 8 | p[n];
  return v;
}
static int name_from_sfo(const char *path, char *out, size_t cap) {
  static unsigned char b[32768];
  FILE *f = fopen(path, "rb");
  if (!f)
    return 0;
  size_t n = fread(b, 1, sizeof b - 1, f);
  fclose(f);
  b[n] = 0;
  if (n < 20 || memcmp(b, "\0PSF", 4))
    return 0;
  size_t keys = rd(b + 8, 4), data = rd(b + 12, 4), cnt = rd(b + 16, 4);
  for (size_t i = 0; i < cnt && 36 + i * 16 <= n; i++) {
    const unsigned char *e = b + 20 + i * 16;
    size_t k = keys + rd(e, 2), d = data + rd(e + 12, 4);
    if (k < n && d < n && !strcmp((char *)b + k, "TITLE")) {
      snprintf(out, cap, "%s", (char *)b + d);
      return out[0] != 0;
    }
  }
  return 0;
}
/* Playden names the game of a title in game-launch.json: "install_id":"steam-220", or gog-, epic-, ea- and local-. */
static void playden_info(game_t *g) {
  char p[256];
  g->playden = 1;
  snprintf(p, sizeof p, HOMEBREW "/%s/game-launch.json", g->tid);
  json_t *j = json_load_file(p, 0, NULL);
  const char *id = json_string_value(json_object_get(j, "install_id"));
  if (id && !strncmp(id, "steam-", 6)) {
    size_t n = strspn(id + 6, "0123456789");
    if (n && n < sizeof g->steam && !id[6 + n])
      strcpy(g->steam, id + 6);
  }
  if (!j)
    logf_("cannot read %s", p);
  json_decref(j);
}
static void game_info(const char *tid, game_t *g) {
  char p[256];
  memset(g, 0, sizeof *g);
  snprintf(g->tid, sizeof g->tid, "%s", tid);
  if (is_playden(tid))
    playden_info(g);
  /* Playden gives a free title to the next game, so its own folder comes before the console's copy. */
  for (int i = g->playden ? -1 : 0; i < (int)(sizeof meta_dirs / sizeof *meta_dirs) && !g->name[0]; i++) {
    if (i < 0)
      snprintf(p, sizeof p, HOMEBREW "/%s/sce_sys/param.json", tid);
    else
      snprintf(p, sizeof p, "%s/%s/param.json", meta_dirs[i], tid);
    json_t *j = json_load_file(p, JSON_DISABLE_EOF_CHECK, NULL);
    if (j) {
      json_t *loc = json_object_get(j, "localizedParameters");
      const char *def = json_string_value(json_object_get(loc, "defaultLanguage"));
      const char *n = json_string_value(json_object_get(json_object_get(loc, "en-US"), "titleName"));
      if (!n && def)
        n = json_string_value(json_object_get(json_object_get(loc, def), "titleName"));
      if (n)
        snprintf(g->name, sizeof g->name, "%s", n);
      const char *id = json_string_value(json_object_get(j, "contentId"));
      if (id)
        g->region = id[0];
      id = json_string_value(json_object_get(j, "conceptId"));
      if (id && *id && strspn(id, "0123456789") == strlen(id) && strlen(id) < sizeof g->concept)
        strcpy(g->concept, id);
      /* 0 = game, media apps have other categories */
      g->skip = !g->playden && json_integer_value(json_object_get(j, "applicationCategoryType")) != 0;
      json_decref(j);
    }
    if (!g->name[0] && i >= 0) {
      snprintf(p, sizeof p, "%s/%s/param.sfo", meta_dirs[i], tid);
      name_from_sfo(p, g->name, sizeof g->name);
    }
  }
  /* snprintf may have cut a UTF-8 character in half */
  size_t n = strlen(g->name);
  if (n == sizeof g->name - 1) {
    while (n && ((unsigned char)g->name[n - 1] & 0xC0) == 0x80)
      n--;
    if (n && (unsigned char)g->name[n - 1] >= 0xC0)
      n--;
    g->name[n] = 0;
  }
  if (!g->name[0] && g->steam[0])
    snprintf(g->name, sizeof g->name, "Steam game %s", g->steam);
  if (!g->name[0])
    snprintf(g->name, sizeof g->name, "%s", g->playden ? "PC game" : tid);
}
/* Looks for a line "TITLEID=https://..." or "steam-APPID=https://...". */
static int cover_from_list(const char *p, const char *tid, char *out, size_t cap) {
  int ok = 0;
  size_t k = strlen(tid);
  while (p && *p) {
    size_t n = strcspn(p, "\r\n");
    if (n > k + 9 && !strncmp(p, tid, k) && !strncmp(p + k, "=https://", 9) && n - k - 1 < cap) {
      memcpy(out, p + k + 1, n - k - 1);
      out[n - k - 1] = 0;
      ok = 1;
    }
    p += n;
    p += strspn(p, "\r\n");
  }
  return ok;
}
static int cover_from_ini(const char *tid, char *out, size_t cap) {
  static char b[65536];
  FILE *f = fopen(F_COVERS, "r");
  if (!f)
    return 0;
  b[fread(b, 1, sizeof b - 1, f)] = 0;
  fclose(f);
  return cover_from_list(b, tid, out, cap);
}
/* The list in this program, then the newest one from the project page, loaded once per start. */
static int cover_from_project(const char *tid, char *out, size_t cap) {
  static buf_t online;
  static int asked;
  if (cover_from_list(covers_ini, tid, out, cap))
    return 1;
  if (!asked) {
    long code = fetch(LIST, &online);
    asked = code != 0;
    if (code != 200 && online.p)
      online.p[0] = 0, online.n = 0;
  }
  return cover_from_list(online.p, tid, out, cap);
}
/* The main picture of the store page. */
static int cover_from_page(const char *html, char *out, size_t cap) {
  static const char *const roles[] = {"\"role\":\"MASTER\"", "\"role\":\"GAMEHUB_COVER_ART\""};
  for (int i = 0; html && i < 2; i++) {
    const char *p = strstr(html, roles[i]), *end = p ? strchr(p, '}') : NULL;
    const char *u = p ? strstr(p, "\"url\":\"" IMAGES) : NULL;
    if (!u || !end || u > end)
      continue;
    u += 7;
    size_t n = strcspn(u, "\"\\?");
    if (n < cap) {
      memcpy(out, u, n);
      out[n] = 0;
      return 1;
    }
  }
  return 0;
}
static json_t *load_cache(void) {
  json_t *cache = json_load_file(F_CACHE, 0, NULL);
  if (!json_is_object(cache)) {
    json_decref(cache);
    cache = json_object();
  }
  return cache;
}
static void save_cache(json_t *cache, const char *key, const char *cover) {
  json_object_set_new(cache, key, json_string(cover));
  char *d = json_dumps(cache, JSON_INDENT(1));
  if (d)
    write_private(F_CACHE, d);
  free(d);
}
/* The banner named by Steam's store. Newer games have no picture at the fixed address. */
static int cover_from_steam_store(const char *json, const char *app, char *out, size_t cap) {
  static const char host[] = ".steamstatic.com";
  json_t *j = json ? json_loads(json, 0, NULL) : NULL;
  const char *u = json_string_value(json_object_get(json_object_get(json_object_get(j, app), "data"), "header_image"));
  int ok = 0;
  if (u && !strncmp(u, "https://", 8)) {
    size_t h = strspn(u + 8, "abcdefghijklmnopqrstuvwxyz0123456789.-"), n = strcspn(u, "?");
    if (u[8 + h] == '/' && h > sizeof host - 1 && !strncmp(u + 8 + h - (sizeof host - 1), host, sizeof host - 1) && n < cap && n < 256) {
      memcpy(out, u, n);
      out[n] = 0;
      ok = 1;
    }
  }
  json_decref(j);
  return ok;
}
/* PC games: own list, project list, saved result, Steam by app ID, neutral picture.
   Everything is stored by Steam app ID, because Playden reuses title IDs. */
static void find_playden_cover(game_t *g) {
  char key[20], url[300];
  int found = 0;
  long code;
  if (g->steam[0]) {
    snprintf(key, sizeof key, "steam-%s", g->steam);
    if (cover_from_ini(key, g->cover, sizeof g->cover))
      return;
  }
  if (cover_from_ini(g->tid, g->cover, sizeof g->cover))
    return;
  if (!g->steam[0]) {
    snprintf(g->cover, sizeof g->cover, "%s", DEFAULT_COVER);
    logf_("cover: not a Steam game, using the neutral one");
    return;
  }
  if (cover_from_project(key, g->cover, sizeof g->cover))
    return;
  json_t *cache = load_cache();
  const char *c = json_string_value(json_object_get(cache, key));
  if (c) {
    snprintf(g->cover, sizeof g->cover, "%s", c);
    json_decref(cache);
    return;
  }
  snprintf(g->cover, sizeof g->cover,
           "https://images.weserv.nl/?url=cdn.cloudflare.steamstatic.com/steam/apps/%s/library_600x900.jpg&w=512&default=" DEFAULT_COVER, g->steam);
  if (access(F_NO_LOOKUP, F_OK) == 0) {
    json_decref(cache);
    return;
  }
  snprintf(url, sizeof url, STEAM_CDN "/steam/apps/%s/library_600x900.jpg", g->steam);
  code = fetch(url, NULL);
  if (code == 200) {
    snprintf(g->cover, sizeof g->cover, "%s", url);
    found = 1;
  } else if (!g_quit) {
    buf_t b = {0};
    snprintf(url, sizeof url, STEAM_STORE "/api/appdetails?appids=%s&filters=basic", g->steam);
    long sc = fetch(url, &b);
    found = sc == 200 && cover_from_steam_store(b.p, g->steam, g->cover, sizeof g->cover);
    free(b.p);
  }
  if (found)
    save_cache(cache, key, g->cover);
  else if (code) /* the picture server answered: the image service would not find one either */
    snprintf(g->cover, sizeof g->cover, "%s", DEFAULT_COVER);
  logf_("cover: %s", found ? g->cover : code ? "none on Steam, using the neutral one" : "Steam not reachable, using the image service");
  json_decref(cache);
}
/* Own list, project list, saved result, store by title ID, store page, neutral picture. Discord loads the picture itself. */
static void find_cover(game_t *g) {
  static const char *const all[] = {"GB/en", "US/en", "JP/ja", "HK/en"};
  const char *own = g->region == 'U' ? "US/en" : g->region == 'J' ? "JP/ja" : g->region == 'H' ? "HK/en" : "GB/en";
  char url[300];
  json_t *cache;
  int found = 0;
  long code = 1;

  if (g->playden) {
    find_playden_cover(g);
    return;
  }
  if (cover_from_ini(g->tid, g->cover, sizeof g->cover) || cover_from_project(g->tid, g->cover, sizeof g->cover))
    return;
  cache = load_cache();
  const char *c = json_string_value(json_object_get(cache, g->tid));
  if (c) {
    snprintf(g->cover, sizeof g->cover, "%s", c);
    json_decref(cache);
    return;
  }
  /* If the console cannot ask the store (DNS blocker), an image service does it for Discord
     and falls back to the neutral picture. The British store knows the most titles. */
  snprintf(g->cover, sizeof g->cover,
           "https://images.weserv.nl/?url=store.playstation.com/store/api/chihiro/00_09_000/titlecontainer/%s/999/%s_00/image"
           "&w=512&default=" DEFAULT_COVER,
           g->region == 'J' || g->region == 'H' ? own : "GB/en", g->tid);
  if (access(F_NO_LOOKUP, F_OK) == 0) {
    json_decref(cache);
    return;
  }
  for (int i = -1; i < 4 && !found && code && !g_quit; i++) {
    const char *s = i < 0 ? own : all[i];
    if (i >= 0 && !strcmp(s, own))
      continue;
    snprintf(url, sizeof url, STORE "/store/api/chihiro/00_09_000/titlecontainer/%s/999/%s_00/image", s, g->tid);
    code = fetch(url, NULL);
    if (code == 200) {
      snprintf(g->cover, sizeof g->cover, "%s", url);
      found = 1;
    }
  }
  if (!found && code && g->concept[0]) {
    buf_t b = {0};
    snprintf(url, sizeof url, STORE "/%s/concept/%s", g->region == 'J' ? "ja-jp" : "en-gb", g->concept);
    code = fetch(url, &b);
    found = code == 200 && cover_from_page(b.p, g->cover, sizeof g->cover);
    free(b.p);
  }
  if (found) {
    save_cache(cache, g->tid, g->cover);
  } else if (code) {
    snprintf(g->cover, sizeof g->cover, "%s", DEFAULT_COVER);
  }
  logf_("cover: %s", found ? g->cover : code ? "none in the store, using the neutral one" : "store not reachable, using the image service");
  json_decref(cache);
}

/* ---- status ---- */
static const char *platform = "ps5";
static int64_t clamp_retry(int fails) {
  int64_t w = 30LL << (fails > 4 ? 4 : fails);
  return w < retry_after ? retry_after : w;
}
static int status_delete(void) {
  if (!session_tok[0])
    return 1;
  json_t *j = json_pack("{s:s}", "token", session_tok);
  char *b = json_dumps(j, 0);
  long code = api_auth("/users/@me/headless-sessions/delete", b ? b : "{}", NULL);
  free(b);
  json_decref(j);
  if ((code >= 200 && code < 300) || code == 400 || code == 404) {
    set_session("");
    return 1;
  }
  return 0;
}
static int status_post(game_t *g, int64_t start) {
  if (!g->cover[0])
    find_cover(g);
  for (;;) {
    int64_t st = start + clock_off, now = (int64_t)time(NULL) + clock_off;
    json_t *a = json_pack("{s:i,s:i,s:s,s:s,s:s,s:s,s:{s:I},s:{s:s,s:s}}", "type", 0, "flags", 0, "application_id", CLIENT_ID,
                          "platform", platform, "name", g->name, "state", "on PlayStation 5", "timestamps", "start",
                          (json_int_t)((st > now ? now : st) * 1000), "assets", "large_image", g->cover, "large_text", g->name);
    json_t *j = json_pack("{s:[o]}", "activities", a), *r;
    if (!j) {
      logf_("cannot build the status");
      return 0;
    }
    if (session_tok[0])
      json_object_set_new(j, "token", json_string(session_tok));
    char *b = json_dumps(j, 0);
    long code = api_auth("/users/@me/headless-sessions", b ? b : "{}", &r);
    free(b);
    json_decref(j);
    const char *t = json_string_value(json_object_get(r, "token"));
    int ok = code >= 200 && code < 300 && t;
    if (ok) {
      if (strcmp(t, session_tok))
        set_session(t);
      json_decref(r);
      return 1;
    }
    json_decref(r);
    if (code == 400 && !strcmp(platform, "ps5")) {
      platform = "desktop";
      continue;
    }
    if ((code == 400 || code == 404) && session_tok[0]) {
      set_session("");
      continue;
    }
    return 0;
  }
}
static void set_live(const char *name, int live) {
  pthread_mutex_lock(&mu);
  snprintf(s_game, sizeof s_game, "%s", name);
  s_live = live;
  pthread_mutex_unlock(&mu);
}

/* ---- web page ---- */
static void send_all(int fd, const char *p, size_t n) {
  while (n) {
    ssize_t w = send(fd, p, n, 0);
    if (w <= 0)
      return;
    p += w;
    n -= (size_t)w;
  }
}
static void reply(int fd, const char *status, const char *type, const char *body, size_t n) {
  char h[400];
  int k = snprintf(h, sizeof h,
                   "HTTP/1.1 %s\r\nContent-Type: %s\r\nContent-Length: %zu\r\nCache-Control: no-store\r\n"
                   "X-Frame-Options: DENY\r\nX-Content-Type-Options: nosniff\r\nConnection: close\r\n\r\n",
                   status, type, n);
  send_all(fd, h, (size_t)k);
  send_all(fd, body, n);
}
static void send_qr(int fd) {
  static uint8_t qr[qrcodegen_BUFFER_LEN_MAX], tmp[qrcodegen_BUFFER_LEN_MAX];
  static char svg[200000];
  char url[256];
  pthread_mutex_lock(&mu);
  snprintf(url, sizeof url, "%s", s_state == WAITING ? s_url : "");
  pthread_mutex_unlock(&mu);
  if (!url[0] || !qrcodegen_encodeText(url, tmp, qr, qrcodegen_Ecc_MEDIUM, 1, 15, qrcodegen_Mask_AUTO, true)) {
    reply(fd, "404 Not Found", "text/plain", "", 0);
    return;
  }
  int s = qrcodegen_getSize(qr);
  size_t n = (size_t)snprintf(svg, sizeof svg, "<svg xmlns=\"http://www.w3.org/2000/svg\" viewBox=\"-3 -3 %d %d\" shape-rendering=\"crispEdges\"><path fill=\"#fff\" d=\"M-3-3h%dv%dh-%dz\"/><path d=\"", s + 6, s + 6, s + 6, s + 6, s + 6);
  for (int y = 0; y < s; y++)
    for (int x = 0; x < s; x++)
      if (qrcodegen_getModule(qr, x, y))
        n += (size_t)snprintf(svg + n, sizeof svg - n, "M%d %dh1v1h-1z", x, y);
  n += (size_t)snprintf(svg + n, sizeof svg - n, "\"/></svg>");
  reply(fd, "200 OK", "image/svg+xml", svg, n);
}
/* Only an IP address or localhost: stops DNS rebinding from web pages. */
static int host_ok(const char *req) {
  const char *h = strcasestr(req, "\r\nhost:");
  char v[64];
  struct in_addr a;
  if (!h)
    return 0;
  h += 7;
  h += strspn(h, " ");
  size_t n = strcspn(h, ":\r\n");
  if (n >= sizeof v)
    return 0;
  memcpy(v, h, n);
  v[n] = 0;
  return !strcasecmp(v, "localhost") || inet_pton(AF_INET, v, &a) == 1;
}
static void serve(int fd, int local) {
  char r[8192];
  size_t n = 0;
  r[0] = 0;
  while (n < sizeof r - 1 && !strstr(r, "\r\n\r\n")) {
    ssize_t k = recv(fd, r + n, sizeof r - 1 - n, 0);
    if (k <= 0)
      return;
    n += (size_t)k;
    r[n] = 0;
  }
  if (!host_ok(r)) {
    reply(fd, "403 Forbidden", "text/plain", "", 0);
  } else if (!strncmp(r, "GET / ", 6) || !strncmp(r, "GET /?", 6)) {
    reply(fd, "200 OK", "text/html; charset=utf-8", page_html, (size_t)(page_html_end - page_html));
  } else if (!strncmp(r, "GET /qr.svg", 11)) {
    send_qr(fd);
  } else if (!strncmp(r, "GET /api/state ", 15)) {
    static const char *const names[] = {"out", "wait", "in"};
    pthread_mutex_lock(&mu);
    json_t *j = json_pack("{s:s,s:s,s:s,s:b,s:s,s:s}", "state", names[s_state], "code", s_state == WAITING ? s_code : "", "game",
                          s_game, "live", s_live, "err", s_err, "version", VERSION);
    pthread_mutex_unlock(&mu);
    char *b = json_dumps(j, 0);
    reply(fd, "200 OK", "application/json", b ? b : "{}", b ? strlen(b) : 2);
    free(b);
    json_decref(j);
  } else if (!strncmp(r, "POST /api/", 10) && strcasestr(r, "\r\nX-Discord-Status:")) {
    int ok = 1;
    pthread_mutex_lock(&mu);
    if (!strncmp(r + 10, "login ", 6))
      w_login = 1, s_err[0] = 0;
    else if (!strncmp(r + 10, "logout ", 7))
      w_logout = 1, s_err[0] = 0;
    else if (!strncmp(r + 10, "quit ", 5) && local)
      g_quit = 1;
    else
      ok = 0;
    pthread_mutex_unlock(&mu);
    reply(fd, ok ? "200 OK" : "404 Not Found", "text/plain", "", 0);
  } else {
    reply(fd, "404 Not Found", "text/plain", "", 0);
  }
}
static void *web(void *u) {
  (void)u;
  int srv = -1;
  while (!g_quit) {
    if (srv < 0) {
      struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(PORT)};
      int one = 1;
      srv = socket(AF_INET, SOCK_STREAM, 0);
      setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
      if (srv < 0 || bind(srv, (struct sockaddr *)&a, sizeof a) != 0 || listen(srv, 8) != 0) {
        logf_("web page: errno %d, trying again", errno);
        if (srv >= 0)
          close(srv);
        srv = -1;
        sleep(3);
        continue;
      }
    }
    struct sockaddr_in p;
    socklen_t l = sizeof p;
    int fd = accept(srv, (struct sockaddr *)&p, &l);
    if (fd < 0) {
      if (errno != EINTR && errno != ECONNABORTED) { /* the network goes away in rest mode */
        close(srv);
        srv = -1;
        sleep(1);
      }
      continue;
    }
    struct timeval tv = {4, 0};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    serve(fd, ntohl(p.sin_addr.s_addr) >> 24 == 127);
    shutdown(fd, SHUT_WR);
    close(fd);
  }
  return NULL;
}
static int connect_local(int fd) {
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(PORT)};
  a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
  int fl = fcntl(fd, F_GETFL), err = 1;
  socklen_t l = sizeof err;
  struct pollfd p = {fd, POLLOUT, 0};
  fcntl(fd, F_SETFL, fl | O_NONBLOCK);
  if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0)
    err = 0;
  else if (errno == EINPROGRESS && poll(&p, 1, 1500) == 1)
    getsockopt(fd, SOL_SOCKET, SO_ERROR, &err, &l);
  fcntl(fd, F_SETFL, fl);
  return err == 0;
}
/* Asks an older copy to clear its status and exit. */
static void stop_old(void) {
  const char q[] = "POST /api/quit HTTP/1.1\r\nHost: 127.0.0.1\r\nX-Discord-Status: 1\r\n\r\n";
  char b[256];
  int fd = socket(AF_INET, SOCK_STREAM, 0);
  struct timeval tv = {4, 0};
  setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof tv);
  int old = connect_local(fd);
  if (old) {
    send_all(fd, q, sizeof q - 1);
    while (recv(fd, b, sizeof b, 0) > 0)
      ;
  }
  close(fd);
  for (int i = 0; old && i < 20; i++) { /* it may still be deleting its status */
    sleep(1);
    fd = socket(AF_INET, SOCK_STREAM, 0);
    old = connect_local(fd);
    close(fd);
  }
}
static void lan_ip(char out[INET_ADDRSTRLEN]) {
  struct sockaddr_in a = {.sin_family = AF_INET, .sin_port = htons(53)};
  socklen_t l = sizeof a;
  int fd = socket(AF_INET, SOCK_DGRAM, 0);
  strcpy(out, "PS5-IP");
  inet_pton(AF_INET, "1.1.1.1", &a.sin_addr); /* UDP connect sends nothing */
  if (connect(fd, (struct sockaddr *)&a, sizeof a) == 0 && getsockname(fd, (struct sockaddr *)&a, &l) == 0)
    inet_ntop(AF_INET, &a.sin_addr, out, INET_ADDRSTRLEN);
  close(fd);
}
static void on_signal(int s) {
  (void)s;
  g_quit = 1;
}

int main(void) {
  char ip[INET_ADDRSTRLEN], msg[200], seen[10] = "", tid[10];
  game_t cur = {0};      /* what is running */
  int posted = 0, same = 0, fails = 0;
  int64_t start = 0, next_try = 0, refresh_at = 0, last = time(NULL);
  struct stat st;
  pthread_t th;

  signal(SIGPIPE, SIG_IGN);
  signal(SIGTERM, on_signal);
  signal(SIGINT, on_signal);
#ifdef __PROSPERO__
  syscall(SYS_thr_set_name, -1, "discord-status.elf");
#endif
  mkdir(DIR_DATA, 0700);
  if (stat(F_LOG, &st) == 0 && st.st_size > 256 * 1024)
    unlink(F_LOG);
  stop_old();
  logf_("start " VERSION);
  curl_global_init(CURL_GLOBAL_DEFAULT);
  load_files();
  if (refresh_tok[0])
    s_state = IN;
  if (pthread_create(&th, NULL, web, NULL) != 0)
    logf_("no web thread");
  lan_ip(ip);
  if (refresh_tok[0])
    snprintf(msg, sizeof msg, "Discord Status: OK\nhttp://%s:%d", ip, PORT);
  else
    snprintf(msg, sizeof msg, "Discord Status: Login\nPS5: http://127.0.0.1:%d\nPC: http://%s:%d", PORT, ip, PORT);
  notify(msg);

  while (!g_quit) {
    int64_t now = time(NULL);
    int login, logout, state;
    if (now - last > 90 && start) { /* rest mode: do not count it as play time */
      start += now - last;
      refresh_at = next_try = now + 5;
    }
    pthread_mutex_lock(&mu);
    login = w_login;
    logout = w_logout;
    w_login = w_logout = 0;
    state = s_state;
    pthread_mutex_unlock(&mu);

    if (logout && state == IN) {
      status_delete();
      char *e = curl_easy_escape(NULL, refresh_tok, 0);
      char body[2300];
      snprintf(body, sizeof body, "client_id=" CLIENT_ID "&token_type_hint=refresh_token&token=%s", e ? e : "");
      curl_free(e);
      if (refresh_tok[0])
        api("/oauth2/token/revoke", 0, body, NULL);
      forget_login();
      set_session("");
      posted = 0;
      set_live(cur.name, 0);
      logf_("logged out");
    } else if (login && state == OUT) {
      login_start();
    } else if (state == WAITING) {
      login_poll();
      if (refresh_tok[0]) { /* signed in: show the game now */
        posted = fails = 0;
        next_try = 0;
      }
    }

    /* a change counts after three equal readings */
    find_game(tid);
    same = strcmp(tid, seen) ? 0 : same + 1;
    strcpy(seen, tid);
    if (same >= 2 && strcmp(tid, cur.tid)) {
      if (tid[0])
        game_info(tid, &cur);
      else
        memset(&cur, 0, sizeof cur);
      logf_("game: %s %s%s", cur.tid[0] ? cur.tid : "none", cur.name, cur.skip ? " (app, not shown)" : "");
      start = tid[0] ? time(NULL) : 0;
      posted = fails = 0;
      next_try = 0;
      set_live(cur.skip ? "" : cur.name, 0);
    }

    pthread_mutex_lock(&mu);
    state = s_state;
    pthread_mutex_unlock(&mu);
    int show = cur.tid[0] && !cur.skip;
    now = time(NULL);
    if (state == IN && now >= next_try) {
      int ok = 1;
      if (!posted && session_tok[0]) { /* old game: Discord keeps its timer unless it is gone first */
        ok = status_delete();
        if (ok && show)
          sleep(2);
      }
      if (ok && show && (!posted || now >= refresh_at)) {
        int first = !posted;
        ok = status_post(&cur, start);
        if (ok) {
          posted = 1;
          refresh_at = time(NULL) + REFRESH_S;
          if (first)
            logf_("shown on Discord: %s (%s)", cur.name, platform);
        }
        set_live(cur.name, ok);
      }
      if (ok)
        fails = 0;
      else
        next_try = time(NULL) + clamp_retry(fails++);
    }
    last = time(NULL);
    for (int i = 0; i < 10 && !g_quit; i++)
      usleep(100000);
  }
  logf_("stop");
  status_delete();
  return 0;
}
