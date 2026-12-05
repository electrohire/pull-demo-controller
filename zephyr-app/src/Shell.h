/*
  Shell.h - a small POSIX-like command shell for the Pull-Down Controller.

  Zephyr port copy for the Route B dual-peripheral app. This file is the
  portable core from the Pull-Down Controller firmware (Shell.h in that repo),
  carried over unchanged except for ONE change, marked PORT below: the
  access-gate session state (authed flag and failed-attempt counter)
  lives in the Shell struct instead of file-static globals, because this
  app runs two independent terminal sessions at once (one per BLE
  identity) and the Arduino build only ever has one. Single-session
  behaviour is identical. Everything else, command set, replies, help
  text and gate rules, is byte for byte the shipping core.

  Portable C++: no Arduino, Zephyr, or OS types. The platform supplies a
  ShellOps table of plain function pointers (motor motion, settings,
  identity) and a line-output callback. The same shell core therefore runs
  in the Arduino build today, in a Zephyr build through a Zephyr adapter,
  and in the host test in tests/host/, unchanged.

  Commands (case-insensitive, one command per line):
    help              list commands
    version           device name, firmware version, target
    status            motor state, limits, run timeout
    limits            limit switch states
    fwd | bck | stop  run forward, run reverse, stop (aliases: rev = bck)
    runout            show the run timeout in ms
    runout <ms>       set the run timeout (also legacy form RUNOUT=<ms>)
    auth <code>       unlock motion and settings for this session
    lock              lock motion and settings again
    passwd <code>     change the access code (auth required)
    name              show the device name
    serial            show the unique per-board serial number
    uptime            milliseconds since boot
    ping              replies "pong"
    echo <text>       replies with <text>
    clear             clear the screen (ANSI, for character transports)
    history           list recently executed commands

  The console model follows the Zephyr shell: a help listing in the
  Zephyr layout with one line per command, help <command> for a single
  command, the clear and history built-ins, and a per-instance command
  history (the adapters supply the Zephyr keymap: arrows and Ctrl-P/N
  for history, Tab completion, Ctrl-A/E/U/W/K/L/C editing). A Zephyr
  build registers this same command set in the native shell, so the
  operator sees one identical console on either platform. Access codes
  are never kept in the history: auth and passwd lines are recorded
  redacted, like the terminal log.

  Access gate (scale-style, adapted from the CRScale maintenance gate):
  motion (fwd/bck) and settings changes (runout set, passwd) are refused
  with "error: locked" until the session authenticates. Read-only
  commands and stop are never gated: stopping is always safe. After 5
  failed auth attempts the session locks out until it is reset. The
  platform adapter calls the shell's resetSession() when a connection
  ends or a new one begins. A platform with no accessCodeIs op has no
  gate.

  Legacy single-word commands FWD, BCK, STOP and RUNOUT=<ms> from the
  0.1.x interface keep working and return the same first reply line (OK /
  Limit Reached) they always did.

  Copyright (c) 2026 ElectroHire, Inc. Licensed to Creative Racing Products.
*/
#ifndef SHELL_H
#define SHELL_H

#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>

struct ShellOps {
  // Motion. tryForward/tryBackward return 0 = OK, 1 = that direction's
  // limit is open, so the command was refused.
  int  (*tryForward)(void *ctx);
  int  (*tryBackward)(void *ctx);
  void (*stop)(void *ctx);
  // State: 0 = idle, 1 = running forward, 2 = running reverse.
  int  (*state)(void *ctx);
  bool (*fwdLimitOpen)(void *ctx);
  // Whether the limit enable jumper is fitted, so the limits are
  // enforced. May be nullptr: enforcement state is then not reported.
  bool (*limitsEnabled)(void *ctx);
  bool (*bckLimitOpen)(void *ctx);
  long (*getRunoutMs)(void *ctx);
  bool (*setRunoutMs)(void *ctx, long ms);   // false = rejected (range or store)
  unsigned long (*uptimeMs)(void *ctx);
  const char *(*deviceName)(void *ctx);
  const char *(*fwVersion)(void *ctx);
  const char *(*targetName)(void *ctx);
  // Unique per-board serial (may be nullptr: reported as "unknown").
  const char *(*deviceSerial)(void *ctx);
  // Access gate. Either may be nullptr: no gate on this platform.
  bool (*accessCodeIs)(void *ctx, const char *code);
  bool (*accessCodeSet)(void *ctx, const char *code);
  // Bench only (BENCH_SIM_LIMITS builds): drive a limit input in
  // software. which: 0 = forward, 1 = backward; open = limit tripped.
  // Never wired in a normal build, and the simlimit command below is
  // compiled out with it.
  void (*simLimit)(void *ctx, int which, bool open);
  void *ctx;
};

// Session state for the access gate (one terminal session per connection).
// PORT: in the Arduino original this state is a pair of file-static
// globals (shellAuthedFlag / shellAuthFails) with shellResetSession() and
// shellSessionAuthed() helpers, because that build has exactly one
// session. Here it is per Shell instance, so the two identity sessions
// gate independently.
#define SHELL_AUTH_MAX_FAILS 5

struct Shell {
  ShellOps ops;
  void (*emit)(void *emitCtx, const char *line);
  void *emitCtx;

  bool authedFlag = false;
  int authFails = 0;
  bool sessionAuthed() { return authedFlag; }
  void resetSession() { authedFlag = false; authFails = 0; }

  void init(const ShellOps &o, void (*e)(void *, const char *), void *eCtx) {
    ops = o; emit = e; emitCtx = eCtx;
  }

  void line(const char *s) { emit(emitCtx, s); }

  // Command history, Zephyr shell style: the last HIST_N executed
  // lines, kept in this shell instance and listed by the history
  // built-in. auth and passwd lines are stored redacted.
  static const int HIST_N = 8;
  char hist[HIST_N][96];
  int histNext = 0;
  int histCount = 0;

  void recordHistory(const char *cmd, const char *args) {
    char *slot = hist[histNext];
    if ((ieq(cmd, "auth") || ieq(cmd, "passwd")) && args && *args) {
      snprintf(slot, 96, "%s (code redacted)", cmd);
    } else if (args && *args) {
      snprintf(slot, 96, "%s %s", cmd, args);
    } else {
      snprintf(slot, 96, "%s", cmd);
    }
    histNext = (histNext + 1) % HIST_N;
    if (histCount < HIST_N) histCount++;
  }

  // Zephyr shell style help: "Available commands:" and one line per
  // command, usage padded, a dash, a one-line description. With an
  // argument, only the matching command's lines are printed.
  void printHelp(const char *only) {
    struct HelpEntry { const char *usage; const char *desc; };
    static const HelpEntry kHelp[] = {
      {"help [command]", "List commands, or show help for one command"},
      {"version", "Show device name, firmware version, and target"},
      {"status", "Show motion state, limits, and settings"},
      {"limits", "Show the limit switch and jumper states"},
      {"name", "Show the advertised device name"},
      {"serial", "Show the unique per-board serial number"},
      {"uptime", "Show milliseconds since boot"},
      {"ping", "Reply pong"},
      {"echo <text>", "Echo the text back"},
      {"clear", "Clear the screen"},
      {"history", "List recently executed commands"},
      {"fwd", "Run the motor forward (auth)"},
      {"bck", "Run the motor backward (auth); rev is an alias"},
      {"stop", "Stop the motor"},
      {"runout", "Show the run timeout in ms"},
      {"runout <ms>", "Set the run timeout in ms, stored on the device (auth)"},
      {"auth <code>", "Unlock motion and settings for this session"},
      {"lock", "Lock motion and settings again"},
      {"passwd <code>", "Change the access code (auth)"},
#ifdef BENCH_SIM_LIMITS
      {"simlimit <dir> <state>", "Bench only: simulate a limit input (auth)"},
#endif
    };
    char out[128];
    bool found = false;
    if (!only || !*only) line("Available commands:");
    for (size_t i = 0; i < sizeof(kHelp) / sizeof(kHelp[0]); i++) {
      if (only && *only) {
        // Match the command word of the usage string.
        char word[24];
        size_t w = 0;
        while (kHelp[i].usage[w] && kHelp[i].usage[w] != ' ' && w < sizeof(word) - 1) {
          word[w] = kHelp[i].usage[w]; w++;
        }
        word[w] = 0;
        if (!ieq(word, only)) continue;
      }
      found = true;
      snprintf(out, sizeof(out), "  %-18s - %s", kHelp[i].usage, kHelp[i].desc);
      line(out);
    }
    if (only && *only && !found) line("error: unknown command (try 'help')");
  }

  void printHistory() {
    if (!histCount) { line("history is empty"); return; }
    char out[112];
    for (int i = 0; i < histCount; i++) {
      int idx = (histNext - histCount + i + HIST_N) % HIST_N;
      snprintf(out, sizeof(out), "  %d  %s", i + 1, hist[idx]);
      line(out);
    }
  }

  static bool ieq(const char *a, const char *b) {
    while (*a && *b) {
      if (tolower((unsigned char)*a) != tolower((unsigned char)*b)) return false;
      a++; b++;
    }
    return *a == *b;
  }

  // Execute one command line (no trailing CR/LF needed). Replies go to emit,
  // one call per line.
  void execute(const char *input) {
    char buf[96];
    size_t n = strlen(input);
    if (n >= sizeof(buf)) n = sizeof(buf) - 1;
    memcpy(buf, input, n); buf[n] = 0;
    while (n && (buf[n - 1] == '\r' || buf[n - 1] == '\n' || buf[n - 1] == ' ')) buf[--n] = 0;
    char *p = buf;
    while (*p == ' ') p++;
    if (!*p) return;

    // Split command word from the rest.
    char *sp = strchr(p, ' ');
    char args[80];
    args[0] = 0;
    if (sp) {
      *sp = 0;
      const char *a = sp + 1;
      while (*a == ' ') a++;
      strncpy(args, a, sizeof(args) - 1); args[sizeof(args) - 1] = 0;
    }
    char out[96];

    recordHistory(p, args);

    bool gated = (ops.accessCodeIs != nullptr);
    bool authed = !gated || authedFlag;

    if (ieq(p, "help")) {
      printHelp(args);
    } else if (ieq(p, "clear")) {
      line("\033[2J\033[H");
    } else if (ieq(p, "history")) {
      printHistory();
    } else if (ieq(p, "version")) {
      snprintf(out, sizeof(out), "%s fw %s (%s)", ops.deviceName(ops.ctx), ops.fwVersion(ops.ctx), ops.targetName(ops.ctx));
      line(out);
    } else if (ieq(p, "name")) {
      line(ops.deviceName(ops.ctx));
    } else if (ieq(p, "serial")) {
      line(ops.deviceSerial ? ops.deviceSerial(ops.ctx) : "unknown");
    } else if (ieq(p, "ping")) {
      line("pong");
    } else if (ieq(p, "uptime")) {
      snprintf(out, sizeof(out), "uptime %lu ms", ops.uptimeMs(ops.ctx));
      line(out);
    } else if (ieq(p, "echo")) {
      line(args);
    } else if (ieq(p, "status")) {
      int s = ops.state(ops.ctx);
      snprintf(out, sizeof(out), "state: %s", s == 1 ? "running-fwd" : s == 2 ? "running-bck" : "idle");
      line(out);
      snprintf(out, sizeof(out), "limits: fwd %s, bck %s",
               ops.fwdLimitOpen(ops.ctx) ? "open" : "closed",
               ops.bckLimitOpen(ops.ctx) ? "open" : "closed");
      line(out);
      if (ops.limitsEnabled) {
        line(ops.limitsEnabled(ops.ctx) ? "limits enforced: yes" : "limits enforced: no (no enable jumper)");
      }
      snprintf(out, sizeof(out), "runout: %ld ms", ops.getRunoutMs(ops.ctx));
      line(out);
      if (ops.deviceSerial) {
        snprintf(out, sizeof(out), "serial: %s", ops.deviceSerial(ops.ctx));
        line(out);
      }
      line(authed ? "auth: yes" : "auth: no (motion locked)");
    } else if (ieq(p, "limits")) {
      snprintf(out, sizeof(out), "limits: fwd %s, bck %s",
               ops.fwdLimitOpen(ops.ctx) ? "open" : "closed",
               ops.bckLimitOpen(ops.ctx) ? "open" : "closed");
      line(out);
      if (ops.limitsEnabled) {
        line(ops.limitsEnabled(ops.ctx) ? "limits enforced: yes" : "limits enforced: no (no enable jumper)");
      }
#ifdef BENCH_SIM_LIMITS
    } else if (ieq(p, "simlimit")) {
      // Bench builds only: simulate the limit switch inputs so the full
      // motion matrix can be tested on an unwired board. Requires auth,
      // like the motion commands it stands in for.
      if (!authed) {
        line("error: locked (auth required)");
      } else if (!ops.simLimit) {
        line("error: simlimit unsupported");
      } else if (strstr(args, "fwd") && strstr(args, "open")) {
        ops.simLimit(ops.ctx, 0, true);
        line("OK simlimit fwd open");
      } else if (strstr(args, "fwd") && strstr(args, "closed")) {
        ops.simLimit(ops.ctx, 0, false);
        line("OK simlimit fwd closed");
      } else if (strstr(args, "bck") && strstr(args, "open")) {
        ops.simLimit(ops.ctx, 1, true);
        line("OK simlimit bck open");
      } else if (strstr(args, "bck") && strstr(args, "closed")) {
        ops.simLimit(ops.ctx, 1, false);
        line("OK simlimit bck closed");
      } else {
        line("error: usage: simlimit fwd|bck open|closed");
      }
#endif
    } else if (ieq(p, "auth")) {
      if (!gated) {
        line("OK auth (no gate on this platform)");
      } else if (authFails >= SHELL_AUTH_MAX_FAILS) {
        line("error: locked out (too many failed attempts, reconnect to retry)");
      } else if (*args && ops.accessCodeIs(ops.ctx, args)) {
        authedFlag = true;
        authFails = 0;
        line("OK auth");
      } else {
        authFails++;
        line("error: auth failed");
      }
    } else if (ieq(p, "lock")) {
      authedFlag = false;
      line("OK locked");
    } else if (ieq(p, "passwd")) {
      if (!authed) {
        line("error: locked (auth required)");
      } else if (!ops.accessCodeSet) {
        line("error: passwd not supported on this platform");
      } else {
        size_t len = strlen(args);
        bool clean = len > 0;
        for (size_t i = 0; i < len; i++) if (args[i] == ' ' || args[i] == '\t') clean = false;
        if (!clean || len < 4 || len > 16) line("error: passwd needs 4 to 16 characters, no spaces");
        else line(ops.accessCodeSet(ops.ctx, args) ? "OK passwd" : "error: passwd not stored");
      }
    } else if (ieq(p, "fwd")) {
      if (!authed) line("error: locked (auth required)");
      else line(ops.tryForward(ops.ctx) == 0 ? "OK" : "Limit Reached");
    } else if (ieq(p, "bck") || ieq(p, "rev")) {
      if (!authed) line("error: locked (auth required)");
      else line(ops.tryBackward(ops.ctx) == 0 ? "OK" : "Limit Reached");
    } else if (ieq(p, "stop")) {
      ops.stop(ops.ctx);
      line("OK");
    } else if (ieq(p, "runout") || strncasecmp(p, "runout=", 7) == 0) {
      const char *valStr = (p[6] == '=') ? p + 7 : args;
      if (!*valStr) {
        snprintf(out, sizeof(out), "runout: %ld ms", ops.getRunoutMs(ops.ctx));
        line(out);
      } else {
        char *end = nullptr;
        long v = strtol(valStr, &end, 10);
        if (!authed) {
          line("error: locked (auth required)");
        } else if (end == valStr || *end != 0) {
          line("error: runout needs a number in ms, e.g. runout 10000");
        } else if (ops.setRunoutMs(ops.ctx, v)) {
          snprintf(out, sizeof(out), "runout: %ld ms", v);
          line(out);
        } else {
          line("error: runout not stored (range is 1000 to 3600000 ms)");
        }
      }
    } else {
      line("error: unknown command (try 'help')");
    }
  }
};

#endif
