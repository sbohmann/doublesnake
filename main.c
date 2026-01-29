#include <errno.h>
#include <fcntl.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <termios.h>
#include <unistd.h>

static struct termios g_old_termios;

static void disable_raw_mode(void) {
    tcsetattr(STDIN_FILENO, TCSAFLUSH, &g_old_termios);

    // Disable mouse reporting (reverse of enable)
    // 1000/1003/1006 off
    write(STDOUT_FILENO, "\x1b[?1000l\x1b[?1003l\x1b[?1006l", 18);
}

static void enable_raw_mode(void) {
    if (tcgetattr(STDIN_FILENO, &g_old_termios) == -1) {
        perror("tcgetattr");
        exit(1);
    }
    atexit(disable_raw_mode);

    struct termios raw = g_old_termios;
    raw.c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON);
    raw.c_oflag &= ~(OPOST);
    raw.c_cflag |= (CS8);
    raw.c_lflag &= ~(ECHO | ICANON | IEXTEN | ISIG);
    raw.c_cc[VMIN] = 0;   // non-blocking read (we use select)
    raw.c_cc[VTIME] = 0;

    if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1) {
        perror("tcsetattr");
        exit(1);
    }

    // Enable mouse reporting:
    // 1000 = clicks, 1003 = motion, 1006 = SGR extended coords (recommended)
    write(STDOUT_FILENO, "\x1b[?1000h\x1b[?1003h\x1b[?1006h", 18);
}

typedef struct {
    int cb;   // button/mask field
    int x;    // 1-based column
    int y;    // 1-based row
    bool down; // true if 'M' (press/drag), false if 'm' (release)
} MouseEvent;

#include <stdbool.h>

static bool parse_int(const char *buf, int len, int *i, int *out) {
    if (*i >= len) return false;

    int v = 0;
    bool any = false;
    while (*i < len && buf[*i] >= '0' && buf[*i] <= '9') {
        any = true;
        v = v * 10 + (buf[*i] - '0');
        (*i)++;
    }
    if (!any) return false;

    *out = v;
    return true;
}

// Try to parse SGR mouse sequence: ESC [ < Cb ; Cx ; Cy (M or m)
// Returns number of bytes consumed on success, 0 if not enough/invalid.
static int parse_sgr_mouse(const char *buf, int len, MouseEvent *out) {
    if (len < 6) return 0;
    if (!(buf[0] == '\x1b' && buf[1] == '[' && buf[2] == '<')) return 0;

    int i = 3;
    int cb, x, y;

    if (!parse_int(buf, len, &i, &cb)) return 0;
    if (i >= len || buf[i] != ';') return 0; i++;

    if (!parse_int(buf, len, &i, &x)) return 0;
    if (i >= len || buf[i] != ';') return 0; i++;

    if (!parse_int(buf, len, &i, &y)) return 0;

    if (i >= len) return 0;
    char kind = buf[i];
    if (kind != 'M' && kind != 'm') return 0;
    i++;

    out->cb = cb;
    out->x = x;
    out->y = y;
    out->down = (kind == 'M');
    return i;
}

int main(void) {
    enable_raw_mode();

    // Make stdin non-blocking (optional; raw mode with VMIN/VTIME already helps)
    int flags = fcntl(STDIN_FILENO, F_GETFL, 0);
    if (flags != -1) fcntl(STDIN_FILENO, F_SETFL, flags | O_NONBLOCK);

    write(STDOUT_FILENO, "Press 'q' to quit. Click/drag mouse to see events.\r\n", 54);

    char buf[4096];
    int buffered = 0;

    while (1) {
        fd_set rfds;
        FD_ZERO(&rfds);
        FD_SET(STDIN_FILENO, &rfds);

        // Wait indefinitely until stdin has data
        int rc = select(STDIN_FILENO + 1, &rfds, NULL, NULL, NULL);
        if (rc == -1) {
            if (errno == EINTR) continue;
            perror("select");
            break;
        }

        if (!FD_ISSET(STDIN_FILENO, &rfds)) continue;

        ssize_t n = read(STDIN_FILENO, buf + buffered, (ssize_t)sizeof(buf) - buffered);
        if (n <= 0) continue;
        buffered += (int)n;

        int i = 0;
        while (i < buffered) {
            // Quit on plain 'q'
            if (buf[i] == 'q') return 0;

            // Try mouse parse
            MouseEvent me;
            int consumed = parse_sgr_mouse(buf + i, buffered - i, &me);
            if (consumed > 0) {
                char line[256];
                // cb bits encode button/wheel/modifiers; x/y are terminal cell coords
                snprintf(line, sizeof(line),
                         "MOUSE: cb=%d x=%d y=%d %s\r\n",
                         me.cb, me.x, me.y, me.down ? "DOWN/DRAG" : "UP");
                write(STDOUT_FILENO, line, strlen(line));
                i += consumed;
                continue;
            }

            // Otherwise, treat as a key byte (including ESC sequences you might want to handle)
            if ((unsigned char)buf[i] >= 32 && (unsigned char)buf[i] < 127) {
                char line[64];
                snprintf(line, sizeof(line), "KEY: '%c'\r\n", buf[i]);
                write(STDOUT_FILENO, line, strlen(line));
                i += 1;
            } else {
                // Print non-printable byte (useful for debugging arrow keys, ESC, etc.)
                char line[64];
                snprintf(line, sizeof(line), "BYTE: 0x%02X\r\n", (unsigned char)buf[i]);
                write(STDOUT_FILENO, line, strlen(line));
                i += 1;
            }
        }

        buffered = 0; // simple strategy: we consumed everything we got
    }

    return 0;
}