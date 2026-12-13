// httpd.c - a very small web server: listens on port 80, answers every
// request with one page, serves 5 requests and exits.
#include "proxima.h"

static char req[2048];

void _start(void) {
    long l = px_tcp_listen(80);
    if (l < 0) { px_write("HTTPD listen failed\n"); px_exit(); }
    px_write("HTTPD listening on port 80\n");
    for (int served = 0; served < 5;) {
        unsigned long from = 0;
        long c = px_tcp_accept(l, 60000, &from);
        if (c < 0) { px_write("HTTPD no visitors for a minute\n"); break; }
        // Read until the blank line that ends the request
        long n = 0;
        int done = 0;
        while (!done && n < (long)sizeof req - 1) {
            long k = px_tcp_recv(c, req + n, (long)sizeof req - 1 - n, 3000);
            if (k <= 0) break;
            n += k;
            for (long i = 3; i < n; i++)
                if (req[i - 3] == '\r' && req[i - 2] == '\n' && req[i - 1] == '\r' && req[i] == '\n') done = 1;
        }
        req[n] = 0;
        char page[512];
        int p = 0;
        px_putstr(page, &p, "<html><body><h1>Proxima OS</h1><p>Served over its own TCP. Request ");
        px_putnum(page, &p, (unsigned long)(served + 1));
        px_putstr(page, &p, ", uptime ");
        px_putnum(page, &p, (unsigned long)px_uptime_ms());
        px_putstr(page, &p, " ms.</p></body></html>\n");
        char head[160];
        int h = 0;
        px_putstr(head, &h, "HTTP/1.0 200 OK\r\nContent-Type: text/html\r\nContent-Length: ");
        px_putnum(head, &h, (unsigned long)p);
        px_putstr(head, &h, "\r\nConnection: close\r\n\r\n");
        px_tcp_send(c, head, h);
        px_tcp_send(c, page, p);
        px_tcp_close(c);
        served++;
        char line[64];
        int k = 0;
        px_putstr(line, &k, "HTTPD served ");
        px_putnum(line, &k, (unsigned long)served);
        line[k++] = '\n';
        line[k] = 0;
        px_write(line);
    }
    px_tcp_close(l);
    px_exit();
}
