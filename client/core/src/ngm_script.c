#include "ngm_script.h"
#include "ngm_value.h"

#include "lauxlib.h"
#include "lua.h"
#include "lualib.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define MEMORY_LIMIT ((size_t)64 * 1024 * 1024)
#define CALL_BUDGET_S 2
#define MAX_DEPTH 16
#define LOCAL_QUEUE 64

typedef struct res_state {
    char name[65];
    lua_State *L;
    size_t mem;
    struct ngm_script *host;
} res_state;

typedef struct local_event {
    char name[NGM_MAX_STR + 1];
    uint16_t len;
    uint8_t args[NGM_MAX_EVENT_ARGS];
} local_event;

struct ngm_script {
    ngm_game_api game;
    ngm_script_env env;
    res_state res[NGM_SCRIPT_MAX_RESOURCES];
    int n;
    uint64_t now_ms;
    clock_t deadline;
    int armed;
    local_event *queue; /* TriggerEvent: run after the current call */
    int queued;
};

/* ------------------------------------------------------------ runtime (Lua) */

static const char PRELUDE[] =
    "local native = __ngm\n"
    "__ngm = nil\n"
    /* text only: Lua does not check bytecode, so a bytecode chunk could reach any memory */
    "local raw_load, raw_pcall, raw_xpcall, raw_resume = load, pcall, xpcall, coroutine.resume\n"
    "function load(chunk, name, mode, env) return raw_load(chunk, name, 't', env) end\n"
    /* the time budget's error must not be caught, or a loop around pcall runs forever */
    "local function pass(ok, ...) if not ok and native.timed_out() then error((...), 0) end return ok, ... end\n"
    "function pcall(...) return pass(raw_pcall(...)) end\n"
    "function xpcall(...) return pass(raw_xpcall(...)) end\n"
    "coroutine.resume = function(...) return pass(raw_resume(...)) end\n"
    "local handlers, net_events, threads = {}, {}, {}\n"
    "local now_ms, cancelled = 0, false\n"
    "local function report(where, err) print(('error in %s: %s'):format(where, tostring(err))) end\n"
    "function AddEventHandler(name, fn)\n"
    "  assert(type(name) == 'string', 'AddEventHandler: event name must be a string')\n"
    "  assert(type(fn) == 'function', 'AddEventHandler: handler must be a function')\n"
    "  local list = handlers[name] or {}\n"
    "  handlers[name] = list\n"
    "  local rec = { name = name, fn = fn }\n"
    "  list[#list + 1] = rec\n"
    "  return rec\n"
    "end\n"
    "function RemoveEventHandler(rec)\n"
    "  local list = rec and handlers[rec.name]\n"
    "  if not list then return end\n"
    "  for i, r in ipairs(list) do if r == rec then table.remove(list, i) return end end\n"
    "end\n"
    "function RegisterNetEvent(name, fn)\n"
    "  net_events[name] = true\n"
    "  if fn then return AddEventHandler(name, fn) end\n"
    "end\n"
    "RegisterClientEvent = RegisterNetEvent\n"
    "function TriggerEvent(name, ...) native.trigger_local(name, ...) end\n"
    "function TriggerServerEvent(name, ...) native.trigger_server(name, ...) end\n"
    "TriggerLatentServerEvent = function(name, _bps, ...) native.trigger_server(name, ...) end\n"
    "function CancelEvent() cancelled = true end\n"
    "function WasEventCanceled() return cancelled end\n"
    "function CreateThread(fn) threads[#threads + 1] = { co = coroutine.create(fn), wake = now_ms } end\n"
    "function Wait(ms)\n"
    "  local _, main = coroutine.running()\n"
    "  if main then error('Wait() only works inside CreateThread / SetTimeout', 2) end\n"
    "  coroutine.yield(tonumber(ms) or 0)\n"
    "end\n"
    "function SetTimeout(ms, fn) CreateThread(function() Wait(ms) fn() end) end\n"
    "local commands = {}\n"
    "function RegisterCommand(name, fn)\n"
    "  assert(type(name) == 'string' and name:match('^[%w_%-]+$'), 'RegisterCommand: invalid command name')\n"
    "  assert(type(fn) == 'function', 'RegisterCommand: handler must be a function')\n"
    "  commands[name:lower()] = fn\n"
    "end\n"
    "function ExecuteCommand(line) native.execute(tostring(line)) end\n"
    "function __ngm_command(name, args, raw)\n"
    "  local fn = commands[name]\n"
    "  if not fn then return false end\n"
    "  local ok, err = xpcall(fn, native.traceback, 0, args, raw)\n"
    "  if not ok then report(\"command '/\" .. name .. \"'\", err) end\n"
    "  return true\n"
    "end\n"
    "function GetGameTimer() return now_ms end\n"
    "Citizen = { CreateThread = CreateThread, Wait = Wait, SetTimeout = SetTimeout, Trace = print }\n"
    "function vector3(x, y, z) return { x = x, y = y, z = z } end\n"
    /* small json */
    "json = {}\n"
    "local function esc(s) return (s:gsub('[%c\"\\\\]', function(c)\n"
    "  local m = { ['\"'] = '\\\\\"', ['\\\\'] = '\\\\\\\\', ['\\n'] = '\\\\n', ['\\r'] = '\\\\r', ['\\t'] = '\\\\t' }\n"
    "  return m[c] or ('\\\\u%04x'):format(c:byte()) end)) end\n"
    "local function enc(v, d)\n"
    "  local t = type(v)\n"
    "  if d > 32 then error('json.encode: too deep') end\n"
    "  if v == nil then return 'null' elseif t == 'boolean' then return tostring(v)\n"
    "  elseif t == 'number' then if v ~= v or v == math.huge or v == -math.huge then return 'null' end\n"
    "    if math.type(v) == 'integer' then return tostring(v) end return ('%.14g'):format(v)\n"
    "  elseif t == 'string' then return '\"' .. esc(v) .. '\"'\n"
    "  elseif t == 'table' then\n"
    "    local n = #v\n"
    "    if n > 0 or next(v) == nil then local o = {} for i = 1, n do o[i] = enc(v[i], d + 1) end return '[' .. table.concat(o, ',') .. ']' end\n"
    "    local o = {} for k, x in pairs(v) do o[#o + 1] = '\"' .. esc(tostring(k)) .. '\":' .. enc(x, d + 1) end\n"
    "    return '{' .. table.concat(o, ',') .. '}'\n"
    "  end\n"
    "  error('json.encode: cannot encode a ' .. t)\n"
    "end\n"
    "function json.encode(v) return enc(v, 0) end\n"
    "function json.decode(s)\n"
    "  local pos = 1\n"
    "  local function ws() pos = s:find('[^ \\t\\r\\n]', pos) or #s + 1 end\n"
    "  local val\n"
    "  local function str()\n"
    "    local out, i = {}, pos + 1\n"
    "    while true do\n"
    "      local c = s:sub(i, i)\n"
    "      if c == '' then error('json: unterminated string') end\n"
    "      if c == '\"' then pos = i + 1 return table.concat(out) end\n"
    "      if c == '\\\\' then\n"
    "        local e = s:sub(i + 1, i + 1)\n"
    "        local m = { b = '\\b', f = '\\f', n = '\\n', r = '\\r', t = '\\t' }\n"
    "        if e == 'u' then out[#out + 1] = utf8.char(tonumber(s:sub(i + 2, i + 5), 16)) i = i + 6\n"
    "        else out[#out + 1] = m[e] or e i = i + 2 end\n"
    "      else out[#out + 1] = c i = i + 1 end\n"
    "    end\n"
    "  end\n"
    "  function val(d)\n"
    "    if d > 32 then error('json: too deep') end\n"
    "    ws()\n"
    "    local c = s:sub(pos, pos)\n"
    "    if c == '{' then\n"
    "      local t = {} pos = pos + 1 ws()\n"
    "      if s:sub(pos, pos) == '}' then pos = pos + 1 return t end\n"
    "      while true do ws() local k = str() ws() pos = pos + 1 t[k] = val(d + 1) ws()\n"
    "        local e = s:sub(pos, pos) pos = pos + 1 if e == '}' then return t end end\n"
    "    elseif c == '[' then\n"
    "      local t = {} pos = pos + 1 ws()\n"
    "      if s:sub(pos, pos) == ']' then pos = pos + 1 return t end\n"
    "      while true do t[#t + 1] = val(d + 1) ws() local e = s:sub(pos, pos) pos = pos + 1 if e == ']' then return t end end\n"
    "    elseif c == '\"' then return str()\n"
    "    elseif s:sub(pos, pos + 3) == 'true' then pos = pos + 4 return true\n"
    "    elseif s:sub(pos, pos + 4) == 'false' then pos = pos + 5 return false\n"
    "    elseif s:sub(pos, pos + 3) == 'null' then pos = pos + 4 return nil\n"
    "    else local num = s:match('^-?%d+%.?%d*[eE]?[-+]?%d*', pos)\n"
    "      if not num or num == '' then error('json: unexpected ' .. c) end\n"
    "      pos = pos + #num return tonumber(num) end\n"
    "  end\n"
    "  local ok, r = pcall(val, 0)\n"
    "  if ok then return r end\n"
    "  return nil\n"
    "end\n"
    /* called by the host */
    "function __ngm_dispatch(name, from_server, ...)\n"
    "  cancelled = false\n"
    "  if from_server and not net_events[name] then return false end\n"
    "  local list = handlers[name]\n"
    "  if not list then return false end\n"
    "  for _, rec in ipairs({ table.unpack(list) }) do\n"
    "    local ok, err = xpcall(rec.fn, native.traceback, ...)\n"
    "    if not ok then report(\"event '\" .. name .. \"'\", err) end\n"
    "  end\n"
    "  return true\n"
    "end\n"
    "function __ngm_tick(t)\n"
    "  now_ms = t\n"
    "  if #threads == 0 then return end\n"
    "  local run = threads\n"
    "  threads = {}\n"
    "  for _, th in ipairs(run) do\n"
    "    if th.wake <= t then\n"
    "      local ok, res = coroutine.resume(th.co)\n"
    "      if not ok then report('thread', native.traceback(res))\n"
    "      elseif coroutine.status(th.co) ~= 'dead' then th.wake = t + (tonumber(res) or 0) threads[#threads + 1] = th end\n"
    "    else threads[#threads + 1] = th end\n"
    "  end\n"
    "end\n";

/* ------------------------------------------------------------ helpers */

static res_state *state_of(lua_State *L) { return *(res_state **)lua_getextraspace(L); }

static void *alloc(void *ud, void *ptr, size_t osize, size_t nsize) {
    res_state *r = (res_state *)ud;
    if (!ptr) osize = 0;
    if (nsize == 0) {
        free(ptr);
        r->mem -= osize;
        return NULL;
    }
    if (nsize > osize && r->mem + (nsize - osize) > MEMORY_LIMIT) return NULL;
    ptr = realloc(ptr, nsize);
    if (ptr) r->mem = r->mem - osize + nsize;
    return ptr;
}

static void budget_hook(lua_State *L, lua_Debug *ar) {
    ngm_script *s = state_of(L)->host;
    (void)ar;
    if (s->armed && clock() > s->deadline) luaL_error(L, "script ran longer than %d s and was stopped", CALL_BUDGET_S);
}

static void arm(ngm_script *s) {
    s->deadline = clock() + (clock_t)CALL_BUDGET_S * CLOCKS_PER_SEC;
    s->armed = 1;
}

/* ---- values: Lua <-> wire format (ngm_value.h) ---- */

typedef struct vbuf { uint8_t *b; size_t cap, pos; int err; } vbuf;

static void vput(vbuf *v, const void *p, size_t n) {
    if (v->err || n > v->cap - v->pos) { v->err = 1; return; }
    memcpy(v->b + v->pos, p, n);
    v->pos += n;
}
static void vput8(vbuf *v, uint8_t x) { vput(v, &x, 1); }
static void vput16(vbuf *v, uint16_t x) { uint8_t b[2] = {(uint8_t)x, (uint8_t)(x >> 8)}; vput(v, b, 2); }
static void vput32(vbuf *v, uint32_t x) { uint8_t b[4] = {(uint8_t)x, (uint8_t)(x >> 8), (uint8_t)(x >> 16), (uint8_t)(x >> 24)}; vput(v, b, 4); }

static void enc_value(lua_State *L, int idx, vbuf *v, int depth) {
    idx = lua_absindex(L, idx);
    if (depth > MAX_DEPTH) { v->err = 1; return; }
    switch (lua_type(L, idx)) {
    case LUA_TBOOLEAN: vput8(v, lua_toboolean(L, idx) ? NGM_VAL_TRUE : NGM_VAL_FALSE); break;
    case LUA_TNUMBER: {
        lua_Integer i;
        double d = lua_tonumber(L, idx);
        if (lua_isinteger(L, idx) && (i = lua_tointeger(L, idx)) >= -2147483647 - 1 && i <= 2147483647) {
            vput8(v, NGM_VAL_INT);
            vput32(v, (uint32_t)(int32_t)i);
        } else {
            uint64_t bits;
            memcpy(&bits, &d, 8);
            vput8(v, NGM_VAL_NUM);
            vput32(v, (uint32_t)bits);
            vput32(v, (uint32_t)(bits >> 32));
        }
        break;
    }
    case LUA_TSTRING: {
        size_t n;
        const char *str = lua_tolstring(L, idx, &n);
        if (n > 0xFFFF) { v->err = 1; return; }
        vput8(v, NGM_VAL_STR);
        vput16(v, (uint16_t)n);
        vput(v, str, n);
        break;
    }
    case LUA_TTABLE: {
        lua_Integer len = (lua_Integer)lua_rawlen(L, idx), count = 0, k;
        lua_pushnil(L);
        while (lua_next(L, idx)) { count++; lua_pop(L, 1); }
        if (len > 0 && len == count && len <= 0xFFFF) {
            vput8(v, NGM_VAL_ARRAY);
            vput16(v, (uint16_t)len);
            for (k = 1; k <= len && !v->err; k++) {
                lua_rawgeti(L, idx, k);
                enc_value(L, -1, v, depth + 1);
                lua_pop(L, 1);
            }
        } else {
            if (count > 0xFFFF) { v->err = 1; return; }
            vput8(v, NGM_VAL_MAP);
            vput16(v, (uint16_t)count);
            lua_pushnil(L);
            while (!v->err && lua_next(L, idx)) {
                enc_value(L, -2, v, depth + 1);
                enc_value(L, -1, v, depth + 1);
                lua_pop(L, 1);
            }
        }
        break;
    }
    default: vput8(v, NGM_VAL_NIL); break; /* functions etc. do not travel */
    }
}

/* Encodes stack values [first, top] as event arguments. Returns length or -1. */
static int enc_args(lua_State *L, int first, uint8_t *buf, size_t cap) {
    vbuf v = {buf, cap, 0, 0};
    int top = lua_gettop(L), i, n = top >= first ? top - first + 1 : 0;
    vput8(&v, NGM_VAL_ARRAY);
    vput16(&v, (uint16_t)n);
    for (i = first; i <= top; i++) enc_value(L, i, &v, 1);
    if (v.err || v.pos > NGM_MAX_EVENT_ARGS) return -1;
    return (int)v.pos;
}

typedef struct vrd { const uint8_t *b; size_t len, pos; } vrd;
static int vtake(vrd *r, size_t n, const uint8_t **p) {
    if (n > r->len - r->pos) return -1;
    *p = r->b + r->pos;
    r->pos += n;
    return 0;
}

/* Pushes one value; returns 0 or -1 (malformed). */
static int dec_value(lua_State *L, vrd *r, int depth) {
    const uint8_t *p;
    unsigned n, i;
    if (depth > MAX_DEPTH || !lua_checkstack(L, 4) || vtake(r, 1, &p)) return -1;
    switch (p[0]) {
    case NGM_VAL_NIL: lua_pushnil(L); return 0;
    case NGM_VAL_FALSE: lua_pushboolean(L, 0); return 0;
    case NGM_VAL_TRUE: lua_pushboolean(L, 1); return 0;
    case NGM_VAL_INT:
        if (vtake(r, 4, &p)) return -1;
        lua_pushinteger(L, (int32_t)((uint32_t)p[0] | (uint32_t)p[1] << 8 | (uint32_t)p[2] << 16 | (uint32_t)p[3] << 24));
        return 0;
    case NGM_VAL_NUM: {
        uint64_t bits = 0;
        double d;
        int k;
        if (vtake(r, 8, &p)) return -1;
        for (k = 7; k >= 0; k--) bits = bits << 8 | p[k];
        memcpy(&d, &bits, 8);
        lua_pushnumber(L, d);
        return 0;
    }
    case NGM_VAL_STR:
        if (vtake(r, 2, &p)) return -1;
        n = (unsigned)(p[0] | p[1] << 8);
        if (vtake(r, n, &p)) return -1;
        lua_pushlstring(L, (const char *)p, n);
        return 0;
    case NGM_VAL_ARRAY:
    case NGM_VAL_MAP: {
        int map = p[0] == NGM_VAL_MAP;
        if (vtake(r, 2, &p)) return -1;
        n = (unsigned)(p[0] | p[1] << 8);
        lua_createtable(L, map ? 0 : (int)n, map ? (int)n : 0);
        for (i = 0; i < n; i++) {
            if (map) {
                if (dec_value(L, r, depth + 1) || dec_value(L, r, depth + 1)) return -1;
                if (lua_isnil(L, -2)) lua_pop(L, 2);
                else lua_rawset(L, -3);
            } else {
                if (dec_value(L, r, depth + 1)) return -1;
                lua_rawseti(L, -2, (lua_Integer)i + 1);
            }
        }
        return 0;
    }
    default:
        return -1;
    }
}

/* Pushes the arguments of an event; returns their count or -1. */
static int dec_args(lua_State *L, const uint8_t *buf, size_t len) {
    vrd r = {buf, len, 0};
    const uint8_t *p;
    unsigned n, i;
    if (len == 0) return 0;
    if (vtake(&r, 1, &p) || p[0] != NGM_VAL_ARRAY || vtake(&r, 2, &p)) return -1;
    n = (unsigned)(p[0] | p[1] << 8);
    for (i = 0; i < n; i++)
        if (dec_value(L, &r, 1)) return -1;
    return r.pos == len ? (int)n : -1;
}

/* ------------------------------------------------------------ natives */

static int n_print(lua_State *L) {
    luaL_Buffer b;
    int i, n = lua_gettop(L);
    luaL_buffinit(L, &b);
    for (i = 1; i <= n; i++) {
        if (i > 1) luaL_addchar(&b, '\t');
        luaL_tolstring(L, i, NULL);
        luaL_addvalue(&b);
    }
    luaL_pushresult(&b);
    printf("[script %s] %s\n", state_of(L)->name, lua_tostring(L, -1));
    fflush(stdout);
    return 0;
}

static int n_timed_out(lua_State *L) {
    ngm_script *s = state_of(L)->host;
    lua_pushboolean(L, s->armed && clock() > s->deadline);
    return 1;
}

static int n_traceback(lua_State *L) {
    const char *msg = luaL_tolstring(L, 1, NULL);
    luaL_traceback(L, L, msg, 1);
    return 1;
}

static int n_trigger_server(lua_State *L) {
    ngm_script *s = state_of(L)->host;
    uint8_t args[NGM_MAX_EVENT_ARGS];
    const char *name = luaL_checkstring(L, 1);
    int n = enc_args(L, 2, args, sizeof(args));
    if (n < 0) return luaL_error(L, "TriggerServerEvent: arguments too large (at most %d bytes)", NGM_MAX_EVENT_ARGS);
    if (strlen(name) > NGM_MAX_STR) return luaL_error(L, "TriggerServerEvent: event name too long");
    if (s->env.send_event) s->env.send_event(s->env.user, name, args, (size_t)n);
    return 0;
}

static int n_trigger_local(lua_State *L) {
    ngm_script *s = state_of(L)->host;
    const char *name = luaL_checkstring(L, 1);
    local_event *e;
    int n;
    if (s->queued >= LOCAL_QUEUE) return luaL_error(L, "TriggerEvent: too many events at once");
    e = &s->queue[s->queued];
    n = enc_args(L, 2, e->args, sizeof(e->args));
    if (n < 0) return luaL_error(L, "TriggerEvent: arguments too large");
    if (strlen(name) > NGM_MAX_STR) return luaL_error(L, "TriggerEvent: event name too long");
    snprintf(e->name, sizeof(e->name), "%s", name);
    e->len = (uint16_t)n;
    s->queued++;
    return 0;
}

static int n_notify(lua_State *L) {
    ngm_script *s = state_of(L)->host;
    const char *text = luaL_checkstring(L, 1);
    if (s->game.notify) s->game.notify(s->game.user, text);
    return 0;
}

static int n_player_ped(lua_State *L) { lua_pushinteger(L, 1); return 1; }
static int n_player_id(lua_State *L) { lua_pushinteger(L, 0); return 1; }

static int n_server_id(lua_State *L) {
    ngm_script *s = state_of(L)->host;
    lua_Integer p = luaL_optinteger(L, 1, 0);
    lua_pushinteger(L, p == 0 && s->env.server_id ? (lua_Integer)s->env.server_id(s->env.user) : p);
    return 1;
}

static int local_state(lua_State *L, ngm_player_state *st) {
    ngm_script *s = state_of(L)->host;
    memset(st, 0, sizeof(*st));
    return s->game.get_local_state && s->game.get_local_state(s->game.user, st);
}

static int n_coords(lua_State *L) {
    ngm_player_state st;
    if (luaL_optinteger(L, 1, 1) != 1 || !local_state(L, &st)) return 0;
    lua_createtable(L, 0, 3);
    lua_pushnumber(L, st.pos[0]); lua_setfield(L, -2, "x");
    lua_pushnumber(L, st.pos[1]); lua_setfield(L, -2, "y");
    lua_pushnumber(L, st.pos[2]); lua_setfield(L, -2, "z");
    return 1;
}

static int n_heading(lua_State *L) {
    ngm_player_state st;
    if (luaL_optinteger(L, 1, 1) != 1 || !local_state(L, &st)) return 0;
    lua_pushnumber(L, st.heading);
    return 1;
}

static int n_in_vehicle(lua_State *L) {
    ngm_player_state st;
    lua_pushboolean(L, luaL_optinteger(L, 1, 1) == 1 && local_state(L, &st) && (st.flags & NGM_FLAG_IN_VEHICLE));
    return 1;
}

static int n_set_coords(lua_State *L) {
    ngm_script *s = state_of(L)->host;
    float pos[3];
    double h = NAN;
    pos[0] = (float)luaL_checknumber(L, 2);
    pos[1] = (float)luaL_checknumber(L, 3);
    pos[2] = (float)luaL_checknumber(L, 4);
    if (lua_isnumber(L, 5)) h = lua_tonumber(L, 5);
    if (!(fabsf(pos[0]) < 100000.0f && fabsf(pos[1]) < 100000.0f && fabsf(pos[2]) < 100000.0f))
        return luaL_error(L, "SetEntityCoords: position out of the world");
    lua_pushboolean(L, s->game.teleport && s->game.teleport(s->game.user, pos, (float)h) == 0);
    return 1;
}

static int n_spawn_vehicle(lua_State *L) {
    ngm_script *s = state_of(L)->host;
    unsigned long long model = 0;
    if (lua_isinteger(L, 1)) {
        model = (unsigned long long)lua_tointeger(L, 1);
    } else {
        const char *hex = luaL_checkstring(L, 1);
        char *end;
        if (hex[0] == '0' && (hex[1] == 'x' || hex[1] == 'X')) hex += 2;
        model = strtoull(hex, &end, 16);
        if (end == hex || *end) return luaL_error(L, "SpawnVehicle: model must be a hex key");
    }
    lua_pushboolean(L, model && s->game.spawn_vehicle && s->game.spawn_vehicle(s->game.user, (uint64_t)model) == 0);
    return 1;
}

static int n_players(lua_State *L) {
    ngm_script *s = state_of(L)->host;
    uint16_t ids[256];
    int i, n = s->env.players ? s->env.players(s->env.user, ids, 256) : 0;
    lua_createtable(L, n + 1, 0);
    lua_pushinteger(L, s->env.server_id ? s->env.server_id(s->env.user) : 0);
    lua_rawseti(L, -2, 1);
    for (i = 0; i < n; i++) {
        lua_pushinteger(L, ids[i]);
        lua_rawseti(L, -2, i + 2);
    }
    return 1;
}

static int n_player_name(lua_State *L) {
    ngm_script *s = state_of(L)->host;
    lua_Integer id = luaL_checkinteger(L, 1);
    const char *name = NULL;
    if (id < 0 || id > 65535) return 0;
    if (s->env.player_name) name = s->env.player_name(s->env.user, (uint16_t)id);
    if (!name) return 0;
    lua_pushstring(L, name);
    return 1;
}

/* Protocol-5 sync values of a player id (FiveM-like names; ids as in GetPlayers). */
static int get_state(lua_State *L, ngm_player_state *st) {
    ngm_script *s = state_of(L)->host;
    lua_Integer id = luaL_checkinteger(L, 1);
    if (id < 0 || id > 65535 || !s->env.player_state) return 0;
    return s->env.player_state(s->env.user, (uint16_t)id, st);
}

static void push_pct(lua_State *L, uint8_t v) {
    if (v == NGM_UNKNOWN_U8) lua_pushnil(L);
    else lua_pushinteger(L, v);
}

static int n_health(lua_State *L) {
    ngm_player_state st;
    if (!get_state(L, &st)) {
        lua_pushnil(L);
        return 1;
    }
    push_pct(L, st.health);
    return 1;
}

static int n_armour(lua_State *L) {
    ngm_player_state st;
    if (!get_state(L, &st)) {
        lua_pushnil(L);
        return 1;
    }
    push_pct(L, st.armour);
    return 1;
}

static int n_weapon(lua_State *L) {
    ngm_player_state st;
    char hex[16];
    if (!get_state(L, &st) || !st.weapon) {
        lua_pushnil(L);
        return 1;
    }
    snprintf(hex, sizeof(hex), "0x%08X", (unsigned)st.weapon);
    lua_pushstring(L, hex);
    return 1;
}

static int flag_native(lua_State *L, uint8_t flag) {
    ngm_player_state st;
    int on = get_state(L, &st) && ((st.flags & flag) || (flag == NGM_FLAG_DEAD && st.health == 0));
    lua_pushboolean(L, on);
    return 1;
}
static int n_aiming(lua_State *L) { return flag_native(L, NGM_FLAG_AIMING); }
static int n_shooting(lua_State *L) { return flag_native(L, NGM_FLAG_SHOOTING); }
static int n_jumping(lua_State *L) { return flag_native(L, NGM_FLAG_JUMPING); }
static int n_crouching(lua_State *L) { return flag_native(L, NGM_FLAG_CROUCHING); }
static int n_dead(lua_State *L) { return flag_native(L, NGM_FLAG_DEAD); }

static int n_vehicle_state(lua_State *L) {
    static const struct { const char *key; uint8_t bit; } bits[] = {
        {"engineOn", NGM_VEH_ENGINE_ON}, {"lights", NGM_VEH_LIGHTS}, {"highBeam", NGM_VEH_HIGH_BEAM},
        {"siren", NGM_VEH_SIREN},        {"horn", NGM_VEH_HORN},     {"doorOpen", NGM_VEH_DOOR_OPEN},
        {"destroyed", NGM_VEH_DESTROYED}};
    ngm_player_state st;
    size_t i;
    if (!get_state(L, &st) || !(st.flags & NGM_FLAG_IN_VEHICLE)) {
        lua_pushnil(L);
        return 1;
    }
    lua_createtable(L, 0, 12);
    if (st.vehicle_model) {
        char hex[24];
        snprintf(hex, sizeof(hex), "0x%016llX", (unsigned long long)st.vehicle_model);
        lua_pushstring(L, hex);
        lua_setfield(L, -2, "model");
    }
    lua_pushinteger(L, st.vehicle_owner);
    lua_setfield(L, -2, "owner");
    lua_pushinteger(L, st.seat);
    lua_setfield(L, -2, "seat");
    for (i = 0; i < sizeof(bits) / sizeof(bits[0]); i++) {
        lua_pushboolean(L, (st.vehicle_flags & bits[i].bit) != 0);
        lua_setfield(L, -2, bits[i].key);
    }
    push_pct(L, st.vehicle_body);
    lua_setfield(L, -2, "bodyHealth");
    push_pct(L, st.vehicle_engine);
    lua_setfield(L, -2, "engineHealth");
    return 1;
}

static int n_resource_name(lua_State *L) {
    lua_pushstring(L, state_of(L)->name);
    return 1;
}

/* LoadResourceFile(resource, path): a downloaded file's contents (assets). */
static int n_load_file(lua_State *L) {
    ngm_script *s = state_of(L)->host;
    const char *res = luaL_checkstring(L, 1), *path = luaL_checkstring(L, 2);
    char local[300];
    FILE *f;
    luaL_Buffer b;
    size_t n;
    if (!s->env.file_path || s->env.file_path(s->env.user, res, path, local, sizeof(local)) != 0) return 0;
    f = fopen(local, "rb");
    if (!f) return 0;
    luaL_buffinit(L, &b);
    do {
        char *p = luaL_prepbuffer(&b);
        n = fread(p, 1, LUAL_BUFFERSIZE, f);
        luaL_addsize(&b, n);
    } while (n == LUAL_BUFFERSIZE);
    fclose(f);
    luaL_pushresult(&b);
    return 1;
}

static const luaL_Reg GLOBALS[] = {
    {"print", n_print},
    {"ShowNotification", n_notify},
    {"PlayerPedId", n_player_ped},
    {"PlayerId", n_player_id},
    {"GetPlayerServerId", n_server_id},
    {"GetEntityCoords", n_coords},
    {"GetEntityHeading", n_heading},
    {"IsPedInAnyVehicle", n_in_vehicle},
    {"SetEntityCoords", n_set_coords},
    {"SpawnVehicle", n_spawn_vehicle},
    {"GetPlayers", n_players},
    {"GetActivePlayers", n_players},
    {"GetPlayerName", n_player_name},
    {"GetPlayerHealth", n_health},
    {"GetPlayerArmour", n_armour},
    {"GetPlayerWeapon", n_weapon},
    {"IsPlayerAiming", n_aiming},
    {"IsPlayerShooting", n_shooting},
    {"IsPlayerJumping", n_jumping},
    {"IsPlayerCrouching", n_crouching},
    {"IsPlayerDead", n_dead},
    {"GetPlayerVehicleState", n_vehicle_state},
    {"GetCurrentResourceName", n_resource_name},
    {"LoadResourceFile", n_load_file},
    {NULL, NULL}};

static int n_execute(lua_State *L);

static const luaL_Reg NATIVE[] = {
    {"execute", n_execute},
    {"trigger_server", n_trigger_server},
    {"trigger_local", n_trigger_local},
    {"traceback", n_traceback},
    {"timed_out", n_timed_out},
    {NULL, NULL}};

/* ------------------------------------------------------------ host */

static int pcall_guarded(ngm_script *s, lua_State *L, int nargs, int nres, const char *where) {
    int rc;
    arm(s);
    rc = lua_pcall(L, nargs, nres, 0);
    s->armed = 0;
    if (rc != LUA_OK) {
        printf("[script %s] error in %s: %s\n", state_of(L)->name, where, lua_tostring(L, -1));
        fflush(stdout);
        lua_pop(L, 1);
        return -1;
    }
    return 0;
}

static res_state *res_get(ngm_script *s, const char *name, int create) {
    int i;
    res_state *r;
    lua_State *L;
    for (i = 0; i < s->n; i++)
        if (!strcmp(s->res[i].name, name)) return &s->res[i];
    if (!create || s->n >= NGM_SCRIPT_MAX_RESOURCES || strlen(name) >= sizeof(r->name)) return NULL;
    r = &s->res[s->n];
    memset(r, 0, sizeof(*r));
    snprintf(r->name, sizeof(r->name), "%s", name);
    r->host = s;
    L = lua_newstate(alloc, r);
    if (!L) return NULL;
    *(res_state **)lua_getextraspace(L) = r;
    r->L = L;
    /* only the safe libraries: no io, os, package, debug */
    luaL_requiref(L, LUA_GNAME, luaopen_base, 1);
    luaL_requiref(L, LUA_COLIBNAME, luaopen_coroutine, 1);
    luaL_requiref(L, LUA_TABLIBNAME, luaopen_table, 1);
    luaL_requiref(L, LUA_STRLIBNAME, luaopen_string, 1);
    luaL_requiref(L, LUA_MATHLIBNAME, luaopen_math, 1);
    luaL_requiref(L, LUA_UTF8LIBNAME, luaopen_utf8, 1);
    lua_settop(L, 0);
    lua_pushnil(L); lua_setglobal(L, "dofile");   /* no files from disk */
    lua_pushnil(L); lua_setglobal(L, "loadfile");
    lua_pushglobaltable(L);
    luaL_setfuncs(L, GLOBALS, 0);
    lua_pop(L, 1);
    luaL_newlib(L, NATIVE);
    lua_setglobal(L, "__ngm");
    lua_sethook(L, budget_hook, LUA_MASKCOUNT, 10000);
    if (luaL_loadbuffer(L, PRELUDE, sizeof(PRELUDE) - 1, "=prelude") != LUA_OK || pcall_guarded(s, L, 0, 0, "prelude") != 0) {
        lua_close(L);
        return NULL;
    }
    s->n++;
    return r;
}

ngm_script *ngm_script_create(const ngm_game_api *game, const ngm_script_env *env) {
    ngm_script *s;
    if (!game || !env) return NULL;
    s = (ngm_script *)calloc(1, sizeof(*s));
    if (!s) return NULL;
    s->queue = (local_event *)calloc(LOCAL_QUEUE, sizeof(local_event));
    if (!s->queue) { free(s); return NULL; }
    s->game = *game;
    s->env = *env;
    return s;
}

void ngm_script_destroy(ngm_script *s) {
    int i;
    if (!s) return;
    for (i = 0; i < s->n; i++) lua_close(s->res[i].L);
    free(s->queue);
    free(s);
}

int ngm_script_resources(const ngm_script *s) { return s ? s->n : 0; }

/* Runs `name` in every resource (from_server: only registered net events). */
static int dispatch(ngm_script *s, const char *name, const uint8_t *args, size_t len, int from_server) {
    int i, handled = 0;
    for (i = 0; i < s->n; i++) {
        lua_State *L = s->res[i].L;
        int n;
        lua_settop(L, 0);
        if (lua_getglobal(L, "__ngm_dispatch") != LUA_TFUNCTION) { lua_settop(L, 0); continue; }
        lua_pushstring(L, name);
        lua_pushboolean(L, from_server);
        n = dec_args(L, args, len);
        if (n < 0) { lua_settop(L, 0); return 0; } /* malformed: nobody gets it */
        if (pcall_guarded(s, L, 2 + n, 1, name) == 0) {
            handled |= lua_toboolean(L, -1);
            lua_pop(L, 1);
        }
    }
    return handled;
}

/* TriggerEvent calls queued by scripts run right after. */
static void run_local(ngm_script *s) {
    int rounds = 0;
    while (s->queued && rounds++ < 256) {
        local_event e = s->queue[0];
        memmove(s->queue, s->queue + 1, (size_t)(s->queued - 1) * sizeof(local_event));
        s->queued--;
        dispatch(s, e.name, e.args, e.len, 0);
    }
    s->queued = 0;
}

int ngm_script_load(ngm_script *s, const char *resource, const char *path, const char *code, size_t len) {
    res_state *r;
    char chunk[128];
    if (!s || !resource || !path || !code) return NGM_ERR_ARG;
    r = res_get(s, resource, 1);
    if (!r) {
        printf("[script %s] cannot create a script state\n", resource);
        return NGM_ERR_FULL;
    }
    snprintf(chunk, sizeof(chunk), "@%s/%s", resource, path);
    /* text only: precompiled chunks could crash the VM */
    if (luaL_loadbufferx(r->L, code, len, chunk, "t") != LUA_OK) {
        printf("[script %s] %s\n", resource, lua_tostring(r->L, -1));
        lua_pop(r->L, 1);
        return NGM_ERR_ARG;
    }
    if (pcall_guarded(s, r->L, 0, 0, path) != 0) return NGM_ERR_ARG;
    run_local(s);
    return NGM_OK;
}

void ngm_script_started(ngm_script *s) {
    int i;
    if (!s) return;
    for (i = 0; i < s->n; i++) {
        uint8_t args[80];
        ngm_args_writer w;
        int n;
        ngm_args_begin(&w, args, sizeof(args));
        ngm_args_add_string(&w, s->res[i].name);
        n = ngm_args_end(&w);
        if (n > 0) dispatch(s, "onClientResourceStart", args, (size_t)n, 0);
    }
    run_local(s);
}

int ngm_script_server_event(ngm_script *s, const char *name, const uint8_t *args, size_t len) {
    int handled;
    if (!s || !name) return 0;
    handled = dispatch(s, name, args, len, 1);
    run_local(s);
    return handled;
}

int ngm_script_command(ngm_script *s, const char *line) {
    char name[64];
    const char *p, *raw;
    size_t n;
    int i, k;
    if (!s || !line) return 0;
    while (*line == ' ' || *line == '/') line++;
    raw = line;
    for (n = 0; line[n] && line[n] != ' ' && n + 1 < sizeof(name); n++) name[n] = (char)((line[n] >= 'A' && line[n] <= 'Z') ? line[n] + 32 : line[n]);
    name[n] = 0;
    if (!n) return 0;
    for (i = 0; i < s->n; i++) {
        lua_State *L = s->res[i].L;
        int handled = 0;
        lua_settop(L, 0);
        if (lua_getglobal(L, "__ngm_command") != LUA_TFUNCTION) { lua_settop(L, 0); continue; }
        lua_pushstring(L, name);
        lua_newtable(L); /* args: the words after the name */
        for (p = line + n, k = 1; *p;) {
            const char *start;
            while (*p == ' ') p++;
            if (!*p) break;
            start = p;
            while (*p && *p != ' ') p++;
            lua_pushlstring(L, start, (size_t)(p - start));
            lua_rawseti(L, -2, k++);
        }
        lua_pushstring(L, raw);
        if (pcall_guarded(s, L, 3, 1, name) == 0) {
            handled = lua_toboolean(L, -1);
            lua_pop(L, 1);
        }
        if (handled) {
            run_local(s);
            return 1;
        }
    }
    return 0;
}

/* ExecuteCommand(line): a client script's command, else the server's. */
static int n_execute(lua_State *L) {
    ngm_script *s = state_of(L)->host;
    const char *line = luaL_checkstring(L, 1);
    char text[NGM_MAX_STR + 1];
    while (*line == ' ' || *line == '/') line++;
    if (!*line) return 0;
    if (ngm_script_command(s, line) == 1) return 0;
    snprintf(text, sizeof(text), "/%s", line);
    if (s->env.send_chat) s->env.send_chat(s->env.user, text);
    return 0;
}

void ngm_script_tick(ngm_script *s, uint64_t now_ms) {
    int i;
    if (!s) return;
    s->now_ms = now_ms;
    for (i = 0; i < s->n; i++) {
        lua_State *L = s->res[i].L;
        lua_settop(L, 0);
        if (lua_getglobal(L, "__ngm_tick") != LUA_TFUNCTION) { lua_settop(L, 0); continue; }
        lua_pushinteger(L, (lua_Integer)now_ms);
        pcall_guarded(s, L, 1, 0, "tick");
    }
    run_local(s);
}
