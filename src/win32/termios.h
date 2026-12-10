/* <termios.h> for gyr built with MSVC (src/win32/msvc.h): the names, so
 * the serial code builds; tcgetattr and tcsetattr fail (ENOSYS), so a
 * serial port is reported as not usable on Windows yet (a file or a pipe,
 * as a capture is, reads as on any host). */
#ifndef GYR_WIN32_TERMIOS_H
#define GYR_WIN32_TERMIOS_H

typedef unsigned int tcflag_t;
typedef unsigned char cc_t;
typedef unsigned int speed_t;

#define NCCS 32
struct termios {
	tcflag_t c_iflag, c_oflag, c_cflag, c_lflag;
	cc_t c_cc[NCCS];
	speed_t c_ispeed, c_ospeed;
};

#define VTIME 5
#define VMIN 6

#define IGNBRK 0000001
#define NOFLSH 0000200
#define ECHOK 0000040
#define ECHOE 0000020
#define ONLCR 0000004
#define IUCLC 0001000
#define INPCK 0000020
#define ECHONL 0000100
#define PARMRK 0000010
#define ISTRIP 0000040
#define IGNCR 0000200
#define BRKINT 0000002
#define INLCR 0000100
#define ICRNL 0000400
#define IXON 0002000
#define IXOFF 0010000
#define OPOST 0000001
#define CSIZE 0000060
#define CS8 0000060
#define CSTOPB 0000100
#define CREAD 0000200
#define PARENB 0000400
#define HUPCL 0002000
#define CLOCAL 0004000
#define CRTSCTS 020000000000
#define ISIG 0000001
#define ICANON 0000002
#define ECHO 0000010
#define IEXTEN 0100000

#define TCSANOW 0
#define TCSADRAIN 1
#define TCSAFLUSH 2
#define TCIFLUSH 0
#define TCOFLUSH 1
#define TCIOFLUSH 2

#define B1200 1200
#define B2400 2400
#define B4800 4800
#define B9600 9600
#define B19200 19200
#define B38400 38400
#define B57600 57600
#define B115200 115200
#define B230400 230400
#define B460800 460800
#define B921600 921600

int tcgetattr(int fd, struct termios *t);
int tcsetattr(int fd, int when, const struct termios *t);
int tcflush(int fd, int queue);
int tcdrain(int fd);
int cfsetispeed(struct termios *t, speed_t s);
int cfsetospeed(struct termios *t, speed_t s);
void cfmakeraw(struct termios *t);

#endif
