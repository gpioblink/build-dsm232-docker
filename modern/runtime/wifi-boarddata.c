/* SPDX-License-Identifier: GPL-2.0-only */
/* Prepare AR6003 board data in the RAM rootfs, before loading ath6kl.
 * Country calibration stays byte-for-byte intact except the factory MAC and
 * the 16-bit XOR checksum of the base 1024-byte EEPROM area.
 */
#include <errno.h>
#include <ctype.h>
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

int main(int argc, char **argv)
{
	unsigned char data[1792], mac[6];
	unsigned int octets[6];
	uint16_t checksum = 0;
	char extra;
	FILE *source;
	int fd, i;
	size_t written = 0;

	if (argc != 4 || strlen(argv[2]) != 17 ||
	    sscanf(argv[2], "%2x:%2x:%2x:%2x:%2x:%2x%c", &octets[0],
		   &octets[1], &octets[2], &octets[3], &octets[4],
		   &octets[5], &extra) != 6) {
		fprintf(stderr, "usage: %s COUNTRY_BDATA FACTORY_MAC OUTPUT\n", argv[0]);
		return 2;
	}
	for (i = 0; i < 6; i++)
		mac[i] = octets[i];
	for (i = 0; i < 17; i++) {
		if ((i % 3 == 2) ? argv[2][i] != ':' : !isxdigit((unsigned char)argv[2][i])) {
			fprintf(stderr, "invalid MAC encoding\n");
			return 2;
		}
	}
	if ((mac[0] & 1) || !memcmp(mac, "\0\0\0\0\0\0", 6)) {
		fprintf(stderr, "invalid unicast factory MAC\n");
		return 2;
	}
	source = fopen(argv[1], "rb");
	if (!source) {
		perror(argv[1]);
		return 1;
	}
	i = fread(data, 1, sizeof(data), source) == sizeof(data) &&
	    fgetc(source) == EOF && !ferror(source);
	fclose(source);
	if (!i) {
		fprintf(stderr, "expected a complete 1792-byte DSM232 board file\n");
		return 1;
	}
	for (i = 0; i < 1024; i += 2)
		checksum ^= data[i] | ((uint16_t)data[i + 1] << 8);
	if (checksum != 0xffff) {
		fprintf(stderr, "source board checksum is invalid\n");
		return 1;
	}
	memcpy(data + 0x16, mac, 6);
	data[4] = data[5] = 0;
	checksum = 0;
	for (i = 0; i < 1024; i += 2)
		checksum ^= data[i] | ((uint16_t)data[i + 1] << 8);
	checksum = ~checksum;
	data[4] = checksum;
	data[5] = checksum >> 8;
	fd = open(argv[3], O_WRONLY | O_CREAT | O_EXCL, 0644);
	if (fd < 0) {
		perror(argv[3]);
		return 1;
	}
	while (written < sizeof(data)) {
		ssize_t n = write(fd, data + written, sizeof(data) - written);
		if (n < 0 && errno == EINTR)
			continue;
		if (n <= 0) {
			perror("board-data write");
			close(fd);
			unlink(argv[3]);
			return 1;
		}
		written += n;
	}
	if (close(fd)) {
		perror("board-data close");
		unlink(argv[3]);
		return 1;
	}
	return 0;
}
