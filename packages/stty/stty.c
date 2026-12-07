/* stty - minimal terminal line settings tool for Miniposix.
 *
 * The live system only needs `stty sane` (and the inverse `stty raw`) so a
 * getty can reset a terminal left in a strange state by a previous login.
 */
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <termios.h>
#include <unistd.h>

static void
set_sane(struct termios *t)
{
	t->c_iflag |= BRKINT | ICRNL | IMAXBEL | IXON;
#ifdef IUTF8
	t->c_iflag |= IUTF8;
#endif
	t->c_iflag &= ~(IGNBRK | PARMRK | INPCK | ISTRIP | INLCR | IGNCR | IXOFF);

	t->c_oflag |= OPOST | ONLCR;

	t->c_cflag |= CREAD;
	t->c_cflag &= ~(CSIZE | PARENB | CSTOPB);
	t->c_cflag |= CS8;

	t->c_lflag |= ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHONL;
#ifdef ECHOCTL
	t->c_lflag |= ECHOCTL;
#endif
#ifdef ECHOKE
	t->c_lflag |= ECHOKE;
#endif
#ifdef IEXTEN
	t->c_lflag |= IEXTEN;
#endif
	t->c_lflag &= ~(NOFLSH | TOSTOP);

	t->c_cc[VINTR] = 3;		/* ^C */
	t->c_cc[VQUIT] = 28;		/* ^\ */
	t->c_cc[VERASE] = 127;		/* DEL */
	t->c_cc[VKILL] = 21;		/* ^U */
	t->c_cc[VEOF] = 4;		/* ^D */
	t->c_cc[VTIME] = 0;
	t->c_cc[VMIN] = 1;
	t->c_cc[VSTART] = 17;		/* ^Q */
	t->c_cc[VSTOP] = 19;		/* ^S */
	t->c_cc[VSUSP] = 26;		/* ^Z */
#ifdef VREPRINT
	t->c_cc[VREPRINT] = 18;		/* ^R */
#endif
#ifdef VWERASE
	t->c_cc[VWERASE] = 23;		/* ^W */
#endif
#ifdef VLNEXT
	t->c_cc[VLNEXT] = 22;		/* ^V */
#endif
#ifdef VDISCARD
	t->c_cc[VDISCARD] = 15;		/* ^O */
#endif

	/* Keep the current line speed: a serial console may be running at a
	 * non-default baud rate, and sane settings are about line discipline,
	 * not throughput. */
}

static void
set_raw(struct termios *t)
{
	t->c_iflag &= ~(BRKINT | ICRNL | INPCK | ISTRIP | IXON |
	    IGNBRK | PARMRK | INLCR | IGNCR | IXOFF);
	t->c_oflag &= ~OPOST;
	t->c_lflag &= ~(ISIG | ICANON | ECHO | ECHOE | ECHOK | ECHONL |
	    NOFLSH | TOSTOP);
	t->c_cflag &= ~(CSIZE | PARENB);
	t->c_cflag |= CS8;
	t->c_cc[VMIN] = 1;
	t->c_cc[VTIME] = 0;
}

static void
usage(void)
{
	fprintf(stderr, "usage: stty sane|raw\n");
	exit(2);
}

int
main(int argc, char **argv)
{
	struct termios t;

	if (argc != 2)
		usage();

	if (tcgetattr(STDIN_FILENO, &t) < 0) {
		fprintf(stderr, "stty: tcgetattr: %s\n", strerror(errno));
		return 1;
	}

	if (strcmp(argv[1], "sane") == 0)
		set_sane(&t);
	else if (strcmp(argv[1], "raw") == 0)
		set_raw(&t);
	else
		usage();

	if (tcsetattr(STDIN_FILENO, TCSANOW, &t) < 0) {
		fprintf(stderr, "stty: tcsetattr: %s\n", strerror(errno));
		return 1;
	}

	return 0;
}
