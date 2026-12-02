#define _POSIX_C_SOURCE 200809L
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <time.h>
#include <errno.h>
#include <fcntl.h>
#include <sys/stat.h>
#include <sys/socket.h>
#include <netinet/in.h>
#define PORT 8080
#define BUFFER_SIZE 8192

/* 指定されたデータをすべて送信する */
int send_all(int fd, const void *buf, size_t size)
{
    const char *p = buf;
    while (size > 0) {
        ssize_t n = write(fd, p, size);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return -1;
        p += n;
        size -= n;
    }
    return 0;
}

/* HTTPレスポンスヘッダの送信 */
int send_header(int fd, int status, size_t length)
{
    char header[1024], date[128];
    time_t now = time(NULL);
    struct tm *gmt = gmtime(&now);
    strftime(date, sizeof(date), "%a, %d %b %Y %H:%M:%S GMT", gmt);
    int n = snprintf(header, sizeof(header),
        "HTTP/1.1 %d %s\r\nDate: %s\r\nContent-Type: text/html\r\n"
        "Content-Length: %zu\r\nConnection: close\r\n\r\n",
        status, status == 200 ? "OK" : "Bad Request", date, length);
    return send_all(fd, header, (size_t)n);
}

void send_error(int fd)
{
    const char body[] = "<html><body><h1>400 Bad Request</h1>"
        "<p>File not found or invalid request.</p></body></html>";
    if (send_header(fd, 400, strlen(body)) == 0)
        send_all(fd, body, strlen(body));
}

/* クライアントからのリクエストを処理 */
void handle_client(int fd)
{
    char request[BUFFER_SIZE], method[16], path[256], version[16];
    char host[256] = "", agent[512] = "", buffer[4096];
    size_t used = 0;
    ssize_t n;
    request[0] = '\0';
    /* HTTPヘッダの終端まで受信 */
    while (strstr(request, "\r\n\r\n") == NULL) {
        if (used == sizeof(request) - 1) {
            send_error(fd);
            return;
        }
        n = read(fd, request + used, sizeof(request) - used - 1);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) return;
        used += n;
        request[used] = '\0';
    }
    if (sscanf(request, "%15s %255s %15s", method, path, version) != 3 ||
        strcmp(method, "GET") != 0 || strcmp(version, "HTTP/1.1") != 0) {
        send_error(fd);
        return;
    }
    /* HostとUser-Agentを取得 */
    char *line = strtok(request, "\r\n");
    while ((line = strtok(NULL, "\r\n")) != NULL) {
        if (strncmp(line, "Host:", 5) == 0)
            sscanf(line + 5, " %255[^\r\n]", host);
        if (strncmp(line, "User-Agent:", 11) == 0)
            sscanf(line + 11, " %511[^\r\n]", agent);
    }
    printf("[PID: %d] %s %s\nHost: %s\nUser-Agent: %s\n\n",
           (int)getpid(), method, path, host, agent);
    fflush(stdout);
    if (strcmp(path, "/") == 0) strcpy(path, "/index.html");
    char *filename = path + 1;
    size_t len = strlen(filename);
    /* 同じディレクトリのHTMLファイルだけを公開 */
    if (path[0] != '/' || strstr(filename, "..") != NULL ||
        strchr(filename, '/') != NULL || len < 5 ||
        strcmp(filename + len - 5, ".html") != 0) {
        send_error(fd);
        return;
    }
    int filefd = open(filename, O_RDONLY | O_NOFOLLOW);
    if (filefd < 0) {
        send_error(fd);
        return;
    }
    struct stat st;
    if (fstat(filefd, &st) < 0 || !S_ISREG(st.st_mode)) {
        close(filefd);
        send_error(fd);
        return;
    }
    if (send_header(fd, 200, (size_t)st.st_size) == 0) {
        while ((n = read(filefd, buffer, sizeof(buffer))) != 0) {
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 || send_all(fd, buffer, n) < 0) break;
        }
    }
    close(filefd);
}

int main(void)
{
    int listenfd, acceptfd, opt = 1;
    struct sockaddr_in addr;
    pid_t pid;
    /* ゾンビプロセスとSIGPIPEへの対策 */
    signal(SIGCHLD, SIG_IGN);
    signal(SIGPIPE, SIG_IGN);
    listenfd = socket(AF_INET, SOCK_STREAM, 0);
    if (listenfd < 0) {
        perror("socket");
        return 1;
    }
    setsockopt(listenfd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(PORT);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    if (bind(listenfd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        perror("bind");
        close(listenfd);
        return 1;
    }
    if (listen(listenfd, 10) < 0) {
        perror("listen");
        close(listenfd);
        return 1;
    }
    printf("Server started: http://localhost:%d/\n", PORT);
    fflush(stdout);
    for (;;) {
        acceptfd = accept(listenfd, NULL, NULL);
        if (acceptfd < 0) {
            if (errno == EINTR) continue;
            perror("accept");
            continue;
        }
        pid = fork();
        if (pid == 0) {
            /* 子プロセス：クライアントとの通信 */
            close(listenfd);
            handle_client(acceptfd);
            close(acceptfd);
            _exit(0);
        } else if (pid > 0) {
            /* 親プロセス：次の接続を受け付ける */
            close(acceptfd);
        } else {
            perror("fork");
            close(acceptfd);
        }
    }
    return 0;
}
