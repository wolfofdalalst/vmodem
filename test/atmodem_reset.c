/* SPDX-License-Identifier: GPL-2.0
 *
 * atmodem_reset - tiny helper that issues the ATMODEM_IOC_RESET ioctl.
 *
 * ioctl() isn't reachable from plain bash, so the demo script shells out
 * to this instead of reimplementing the command set. Not part of the
 * kernel module build; compile with plain gcc against /dev/atmodem0.
 */

#include <stdio.h>
#include <string.h>
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#include <sys/ioctl.h>

/* Must match the definition in atmodem.c. */
#define ATMODEM_IOC_MAGIC	'a'
#define ATMODEM_IOC_RESET	_IO(ATMODEM_IOC_MAGIC, 0)

int main(int argc, char **argv)
{
	const char *dev = argc > 1 ? argv[1] : "/dev/atmodem0";
	int fd, ret;

	fd = open(dev, O_RDWR);
	if (fd < 0) {
		fprintf(stderr, "atmodem_reset: open(%s): %s\n", dev, strerror(errno));
		return 1;
	}

	ret = ioctl(fd, ATMODEM_IOC_RESET);
	if (ret < 0) {
		fprintf(stderr, "atmodem_reset: ioctl: %s\n", strerror(errno));
		close(fd);
		return 1;
	}

	close(fd);
	printf("atmodem_reset: state machine reset to SEARCHING\n");
	return 0;
}
