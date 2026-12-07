/* more - minimal pager for Miniposix.
 *
 * Reads files (or standard input) and pauses after each screenful. When there
 * is no controlling terminal, or output is redirected, it behaves like cat so
 * it remains useful in pipelines.
 */
#define _POSIX_C_SOURCE 200809L
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <unistd.h>

static int ttyfd = -1;

static int
terminal_rows(void)
{
	struct winsize ws;

	if (ttyfd >= 0 && ioctl(ttyfd, TIOCGWINSZ, &ws) == 0 && ws.ws_row > 2)
		return ws.ws_row - 2;
	return 22;
}

static void
prompt(void)
{
	char c = '\n';

	(void)write(STDOUT_FILENO, "--More--", 8);
	if (read(ttyfd, &c, 1) != 1)
		c = 'q';
	(void)write(STDOUT_FILENO, "\r        \r", 10);
	if (c == 'q' || c == 'Q')
		exit(0);
}

static void
page(FILE *fp)
{
	char *line = NULL;
	size_t cap = 0;
	ssize_t n;
	int rows = terminal_rows();
	int used = 0;

	while ((n = getline(&line, &cap, fp)) != -1) {
		if (fwrite(line, 1, (size_t)n, stdout) != (size_t)n) {
			perror("more: write");
			free(line);
			exit(1);
		}
		if (line[n - 1] == '\n')
			used++;
		if (used >= rows) {
			fflush(stdout);
			prompt();
			used = 0;
		}
	}
	free(line);
}

int
main(int argc, char **argv)
{
	int i;

	if (!isatty(STDOUT_FILENO)) {
		/* No paging for redirected output. */
		if (argc <= 1) {
			char buf[8192];
			size_t n;
			while ((n = fread(buf, 1, sizeof(buf), stdin)) > 0)
				(void)fwrite(buf, 1, n, stdout);
			return 0;
		}
		for (i = 1; i < argc; i++) {
			FILE *fp = fopen(argv[i], "r");
			char buf[8192];
			size_t n;
			if (!fp) {
				perror(argv[i]);
				continue;
			}
			while ((n = fread(buf, 1, sizeof(buf), fp)) > 0)
				(void)fwrite(buf, 1, n, stdout);
			fclose(fp);
		}
		return 0;
	}

	ttyfd = open("/dev/tty", O_RDONLY);
	if (ttyfd < 0) {
		/* No controlling terminal: fall back to a plain copy. */
		if (argc <= 1) {
			char buf[8192];
			size_t n;
			while ((n = fread(buf, 1, sizeof(buf), stdin)) > 0)
				(void)fwrite(buf, 1, n, stdout);
			return 0;
		}
		for (i = 1; i < argc; i++) {
			FILE *fp = fopen(argv[i], "r");
			char buf[8192];
			size_t n;
			if (!fp) {
				perror(argv[i]);
				continue;
			}
			while ((n = fread(buf, 1, sizeof(buf), fp)) > 0)
				(void)fwrite(buf, 1, n, stdout);
			fclose(fp);
		}
		return 0;
	}

	if (argc <= 1) {
		page(stdin);
	} else {
		for (i = 1; i < argc; i++) {
			FILE *fp = fopen(argv[i], "r");
			if (!fp) {
				perror(argv[i]);
				continue;
			}
			if (argc > 2)
				printf("::::::::: %s :::::::::\n", argv[i]);
			page(fp);
			fclose(fp);
		}
	}

	close(ttyfd);
	return 0;
}
