/*
 * FreshMart Billing - web server written in C
 * The browser shows index.html; every price, GST and total is calculated here in C.
 *
 * Compile (Linux / Mac):  gcc billing_server.c -o billing_server
 * Compile (Windows):      gcc billing_server.c -o billing_server -lws2_32
 * Run, then open:         http://localhost:8080
 * Keep index.html in the same folder as the program. Stop with Ctrl+C.
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <ctype.h>
#include <time.h>

#ifdef _WIN32
  #include <winsock2.h>
  typedef SOCKET sock_t;
  #define CLOSESOCK closesocket
#else
  #include <sys/socket.h>
  #include <netinet/in.h>
  #include <arpa/inet.h>
  #include <unistd.h>
  typedef int sock_t;
  #define CLOSESOCK close
  #define INVALID_SOCKET (-1)
#endif

#define PORT 8080
#define MAX_CART 50
#define LINE 34

typedef struct { const char *code, *name, *cat; double price; int gst; } Product;

/* To add a product, add one row here and restart the program. */
static Product products[] = {
    {"1001", "Basmati rice 1 kg",  "Grocery",   120, 5},
    {"1002", "Toor dal 1 kg",      "Grocery",   165, 5},
    {"1003", "Atta 5 kg",          "Grocery",   260, 0},
    {"1004", "Sugar 1 kg",         "Grocery",    48, 5},
    {"1005", "Sunflower oil 1 L",  "Grocery",   145, 5},
    {"1006", "Salt 1 kg",          "Grocery",    25, 0},
    {"1007", "Moong dal 1 kg",     "Grocery",   140, 5},
    {"1008", "Jaggery 500 g",      "Grocery",    55, 0},
    {"1009", "Red chilli powder",  "Grocery",    70, 5},
    {"2001", "Milk 500 ml",        "Dairy",      30, 0},
    {"2002", "Curd 400 g",         "Dairy",      40, 0},
    {"2003", "Paneer 200 g",       "Dairy",      90, 5},
    {"2004", "Butter 100 g",       "Dairy",      58, 12},
    {"3001", "Bananas 1 dozen",    "Produce",    60, 0},
    {"3002", "Tomatoes 1 kg",      "Produce",    35, 0},
    {"3003", "Onions 1 kg",        "Produce",    40, 0},
    {"3004", "Apples 1 kg",        "Produce",   180, 0},
    {"4001", "Potato chips",       "Snacks",     20, 12},
    {"4002", "Biscuits",           "Snacks",     30, 18},
    {"4003", "Chocolate bar",      "Snacks",     50, 18},
    {"5001", "Cola 750 ml",        "Drinks",     40, 28},
    {"5002", "Orange juice 1 L",   "Drinks",    110, 12},
    {"5003", "Tea 250 g",          "Drinks",    130, 5},
    {"6001", "Soap pack of 3",     "Household", 105, 18},
    {"6002", "Detergent 1 kg",     "Household", 135, 18},
    {"6003", "Toothpaste",         "Household",  85, 18}
};
static const int NPROD = sizeof(products) / sizeof(products[0]);

typedef struct {
    int n, idx[MAX_CART], qty[MAX_CART];
    double sub, disc, gst, exact;
    int total;
} Bill;

static int bill_no = 1, bills_today = 0;
static double sales_today = 0;

/* ---------- small helpers ---------- */
static void app(char *b, size_t n, const char *fmt, ...) {
    size_t l = strlen(b);
    va_list a;
    if (l >= n - 1) return;
    va_start(a, fmt);
    vsnprintf(b + l, n - l, fmt, a);
    va_end(a);
}

static void json_escape(char *dst, size_t size, const char *src) {
    size_t o = 0;
    for (; *src && o + 3 < size; src++) {
        if (*src == '\n') { dst[o++] = '\\'; dst[o++] = 'n'; }
        else if (*src == '"' || *src == '\\') { dst[o++] = '\\'; dst[o++] = *src; }
        else if ((unsigned char)*src >= 32) dst[o++] = *src;
    }
    dst[o] = '\0';
}

static int get_param(const char *body, const char *key, char *out, size_t size) {
    const char *p = strstr(body, key);
    size_t i = 0;
    out[0] = '\0';
    if (!p || (p != body && p[-1] != '&')) return 0;
    p += strlen(key);
    while (*p && *p != '&' && i < size - 1) out[i++] = *p++;
    out[i] = '\0';
    return 1;
}

static int find_code(const char *code) {
    int i;
    for (i = 0; i < NPROD; i++)
        if (strcmp(products[i].code, code) == 0) return i;
    return -1;
}

/* ---------- billing engine ---------- */
static int parse_items(const char *s, Bill *b) {
    char tmp[1024], *t, *colon;
    strncpy(tmp, s, sizeof tmp - 1);
    tmp[sizeof tmp - 1] = '\0';
    b->n = 0;
    for (t = strtok(tmp, ","); t; t = strtok(NULL, ",")) {
        int qty, i;
        colon = strchr(t, ':');
        if (!colon) return 0;
        *colon = '\0';
        qty = atoi(colon + 1);
        i = find_code(t);
        if (i < 0 || qty < 1 || qty > 999 || b->n >= MAX_CART) return 0;
        b->idx[b->n] = i;
        b->qty[b->n] = qty;
        b->n++;
    }
    return b->n > 0;
}

static void calculate(Bill *b, double discount_pct) {
    double d = discount_pct / 100.0;
    int i;
    b->sub = b->gst = 0;
    for (i = 0; i < b->n; i++) {
        Product *p = &products[b->idx[i]];
        double line = p->price * b->qty[i];
        b->sub += line;
        b->gst += line * (1 - d) * p->gst / 100.0;
    }
    b->disc = b->sub * d;
    b->exact = b->sub - b->disc + b->gst;
    b->total = (int)(b->exact + 0.5);
}

static void line_out(char *buf, size_t size, const char *a, const char *b) {
    int pad = LINE - (int)strlen(a) - (int)strlen(b);
    if (pad < 1) pad = 1;
    app(buf, size, "%s%*s%s\n", a, pad, "", b);
}

static void build_receipt(char *buf, size_t size, Bill *b, const char *mode, double cash) {
    char left[96], right[32], when[40];
    int i;
    time_t now = time(NULL);
    strftime(when, sizeof when, "%d-%m-%Y %H:%M", localtime(&now));
    buf[0] = '\0';
    app(buf, size, "      FRESHMART SUPERMARKET\n   Hyderabad - GSTIN 36ABCDE1234F1Z5\n");
    app(buf, size, "----------------------------------\nBill #%04d\n%s\n", bill_no, when);
    app(buf, size, "----------------------------------\n");
    for (i = 0; i < b->n; i++) {
        Product *p = &products[b->idx[i]];
        app(buf, size, "%s\n", p->name);
        snprintf(left, sizeof left, "  %d x %.2f (GST %d%%)", b->qty[i], p->price, p->gst);
        snprintf(right, sizeof right, "%.2f", p->price * b->qty[i]);
        line_out(buf, size, left, right);
    }
    app(buf, size, "----------------------------------\n");
    snprintf(right, sizeof right, "%.2f", b->sub);               line_out(buf, size, "Subtotal", right);
    snprintf(right, sizeof right, "-%.2f", b->disc);             line_out(buf, size, "Discount", right);
    snprintf(right, sizeof right, "%.2f", b->gst);               line_out(buf, size, "GST", right);
    snprintf(right, sizeof right, "%.2f", b->total - b->exact);  line_out(buf, size, "Round off", right);
    app(buf, size, "==================================\n");
    snprintf(right, sizeof right, "Rs.%d.00", b->total);         line_out(buf, size, "TOTAL", right);
    app(buf, size, "==================================\nPaid by: %s\n", mode);
    if (strcmp(mode, "Cash") == 0) {
        snprintf(right, sizeof right, "%.2f", cash);             line_out(buf, size, "Cash", right);
        snprintf(right, sizeof right, "%.2f", cash - b->total);  line_out(buf, size, "Change", right);
    }
    app(buf, size, "\n   Thank you! Visit again.\n");
}

/* POST /api/bill  body: items=1001:2,2001:1&discount=10&mode=Cash&cash=500&final=1 */
static void handle_bill(const char *body, char *resp, size_t size) {
    char items[1024], num[32], mode[16], rcpt[8192], esc[16384];
    Bill b;
    double disc = 0, cash = 0;
    int final;

    get_param(body, "items=", items, sizeof items);
    if (!parse_items(items, &b)) {
        snprintf(resp, size, "{\"ok\":false,\"error\":\"The bill has no valid items.\"}");
        return;
    }
    if (get_param(body, "discount=", num, sizeof num)) disc = atof(num);
    if (disc < 0 || disc > 50) {
        snprintf(resp, size, "{\"ok\":false,\"error\":\"Discount must be between 0 and 50.\"}");
        return;
    }
    get_param(body, "mode=", mode, sizeof mode);
    if (strcmp(mode, "UPI") && strcmp(mode, "Card")) strcpy(mode, "Cash");
    if (get_param(body, "cash=", num, sizeof num)) cash = atof(num);
    final = get_param(body, "final=", num, sizeof num) && num[0] == '1';

    calculate(&b, disc);

    if (!final) {
        snprintf(resp, size, "{\"ok\":true,\"sub\":%.2f,\"disc\":%.2f,\"gst\":%.2f,\"total\":%d}",
                 b.sub, b.disc, b.gst, b.total);
        return;
    }
    if (strcmp(mode, "Cash") == 0 && cash < b.total) {
        snprintf(resp, size, "{\"ok\":false,\"error\":\"Cash received is less than the total of Rs.%d. Enter Rs.%d or more.\"}",
                 b.total, b.total);
        return;
    }
    build_receipt(rcpt, sizeof rcpt, &b, mode, cash);
    {   /* keep a record of every bill */
        FILE *f = fopen("bills.txt", "a");
        if (f) { fprintf(f, "%s\n\n", rcpt); fclose(f); }
    }
    json_escape(esc, sizeof esc, rcpt);
    bill_no++;
    bills_today++;
    sales_today += b.total;
    snprintf(resp, size,
             "{\"ok\":true,\"sub\":%.2f,\"disc\":%.2f,\"gst\":%.2f,\"total\":%d,"
             "\"bills\":%d,\"sales\":%.2f,\"next\":%d,\"receipt\":\"%s\"}",
             b.sub, b.disc, b.gst, b.total, bills_today, sales_today, bill_no, esc);
}

static void handle_products(char *resp, size_t size) {
    int i;
    resp[0] = '\0';
    app(resp, size, "{\"bills\":%d,\"sales\":%.2f,\"next\":%d,\"products\":[", bills_today, sales_today, bill_no);
    for (i = 0; i < NPROD; i++)
        app(resp, size, "%s{\"code\":\"%s\",\"name\":\"%s\",\"cat\":\"%s\",\"price\":%.2f,\"gst\":%d}",
            i ? "," : "", products[i].code, products[i].name, products[i].cat, products[i].price, products[i].gst);
    app(resp, size, "]}");
}

/* ---------- HTTP ---------- */
static void send_all(sock_t c, const char *data, size_t len) {
    while (len > 0) {
        int n = send(c, data, (int)len, 0);
        if (n <= 0) return;
        data += n;
        len -= n;
    }
}

static void respond(sock_t c, int code, const char *type, const char *body, size_t len) {
    char head[256];
    int n = snprintf(head, sizeof head,
        "HTTP/1.1 %d %s\r\nContent-Type: %s\r\nContent-Length: %lu\r\nConnection: close\r\n\r\n",
        code, code == 200 ? "OK" : "Not Found", type, (unsigned long)len);
    send_all(c, head, n);
    send_all(c, body, len);
}

static void serve_index(sock_t c) {
    FILE *f = fopen("index.html", "rb");
    char *data;
    long len;
    if (!f) {
        const char *m = "index.html not found. Put it in the same folder as this program.";
        respond(c, 404, "text/plain", m, strlen(m));
        return;
    }
    fseek(f, 0, SEEK_END);
    len = ftell(f);
    rewind(f);
    data = malloc(len + 1);
    if (data && fread(data, 1, len, f) == (size_t)len) respond(c, 200, "text/html; charset=utf-8", data, len);
    free(data);
    fclose(f);
}

static void handle(sock_t c) {
    static char req[20000], low[2048], resp[24000];
    char method[8] = "", path[256] = "";
    int total = 0, hdr_end = -1, need = 0;

    while (total < (int)sizeof req - 1) {
        char *he;
        int n = recv(c, req + total, (int)sizeof req - 1 - total, 0);
        if (n <= 0) break;
        total += n;
        req[total] = '\0';
        he = strstr(req, "\r\n\r\n");
        if (he) {
            if (hdr_end < 0) {
                size_t hl = (size_t)(he - req), i;
                char *cl;
                if (hl > sizeof low - 1) hl = sizeof low - 1;
                for (i = 0; i < hl; i++) low[i] = (char)tolower((unsigned char)req[i]);
                low[hl] = '\0';
                cl = strstr(low, "content-length:");
                need = cl ? atoi(cl + 15) : 0;
                hdr_end = (int)(he - req) + 4;
            }
            if (total >= hdr_end + need) break;
        }
    }
    if (hdr_end < 0) return;
    sscanf(req, "%7s %255s", method, path);

    if (!strcmp(method, "GET") && (!strcmp(path, "/") || !strcmp(path, "/index.html"))) {
        serve_index(c);
    } else if (!strcmp(method, "GET") && !strcmp(path, "/api/products")) {
        handle_products(resp, sizeof resp);
        respond(c, 200, "application/json", resp, strlen(resp));
    } else if (!strcmp(method, "POST") && !strcmp(path, "/api/bill")) {
        handle_bill(req + hdr_end, resp, sizeof resp);
        respond(c, 200, "application/json", resp, strlen(resp));
    } else {
        respond(c, 404, "text/plain", "Not found", 9);
    }
}

int main(void) {
    sock_t s, c;
    struct sockaddr_in addr;
    int yes = 1;
#ifdef _WIN32
    WSADATA wsa;
    if (WSAStartup(MAKEWORD(2, 2), &wsa) != 0) { printf("Could not start Winsock.\n"); return 1; }
#endif
    s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) { printf("Could not create socket.\n"); return 1; }
    setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&yes, sizeof yes);
    memset(&addr, 0, sizeof addr);
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = inet_addr("127.0.0.1");   /* this computer only */
    addr.sin_port = htons(PORT);
    if (bind(s, (struct sockaddr *)&addr, sizeof addr) != 0) {
        printf("Port %d is busy. Close the other program or change PORT.\n", PORT);
        return 1;
    }
    listen(s, 10);
    printf("FreshMart billing server running.\nOpen http://localhost:%d in your browser. Press Ctrl+C to stop.\n", PORT);
    for (;;) {
        c = accept(s, NULL, NULL);
        if (c == INVALID_SOCKET) continue;
        handle(c);
        CLOSESOCK(c);
    }
    return 0;
}