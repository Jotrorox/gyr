/* The kernel uapi facts hal.linux uses (docs/hal_linux.md §2), as the
 * kernel's own headers state them on the lp64 AArch64 ABI: ioctl numbers,
 * struct sizes and field offsets, flags. Not in the suite: uapi.sh builds
 * it with a Linux C compiler (LINUX_CC, else zig cc -target
 * aarch64-linux-musl) and compares its output with uapi.txt, which
 * layout.gyr's run prints from hal.linux's constants (the suite's half).
 * A test program, not compiler code: the libc-only rule is the compiler's. */
#include <stddef.h>
#include <stdio.h>
#include <linux/gpio.h>
#include <linux/i2c.h>
#include <linux/i2c-dev.h>
#include <linux/spi/spidev.h>
#include <asm/termbits.h>
#include <asm/ioctls.h>

#define N(x) printf("%s %llu\n", #x, (unsigned long long)(x))
#define S(t) printf("sizeof %s %zu\n", #t, sizeof(struct t))
#define O(t, f) printf("offsetof %s.%s %zu\n", #t, #f, offsetof(struct t, f))

int main(void)
{
	/* GPIO character device, v2 (linux/gpio.h) */
	N(GPIO_GET_CHIPINFO_IOCTL);
	N(GPIO_V2_GET_LINE_IOCTL);
	N(GPIO_V2_LINE_SET_CONFIG_IOCTL);
	N(GPIO_V2_LINE_GET_VALUES_IOCTL);
	N(GPIO_V2_LINE_SET_VALUES_IOCTL);
	N(GPIO_MAX_NAME_SIZE);
	N(GPIO_V2_LINES_MAX);
	N(GPIO_V2_LINE_NUM_ATTRS_MAX);
	N(GPIO_V2_LINE_FLAG_ACTIVE_LOW);
	N(GPIO_V2_LINE_FLAG_INPUT);
	N(GPIO_V2_LINE_FLAG_OUTPUT);
	N(GPIO_V2_LINE_FLAG_EDGE_RISING);
	N(GPIO_V2_LINE_FLAG_EDGE_FALLING);
	N(GPIO_V2_LINE_FLAG_OPEN_DRAIN);
	N(GPIO_V2_LINE_FLAG_BIAS_PULL_UP);
	N(GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN);
	N(GPIO_V2_LINE_FLAG_BIAS_DISABLED);
	N(GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES);
	N(GPIO_V2_LINE_EVENT_RISING_EDGE);
	N(GPIO_V2_LINE_EVENT_FALLING_EDGE);
	S(gpiochip_info);
	O(gpiochip_info, lines);
	S(gpio_v2_line_attribute);
	O(gpio_v2_line_attribute, values);
	S(gpio_v2_line_config_attribute);
	O(gpio_v2_line_config_attribute, mask);
	S(gpio_v2_line_config);
	O(gpio_v2_line_config, num_attrs);
	O(gpio_v2_line_config, attrs);
	S(gpio_v2_line_request);
	O(gpio_v2_line_request, consumer);
	O(gpio_v2_line_request, config);
	O(gpio_v2_line_request, num_lines);
	O(gpio_v2_line_request, event_buffer_size);
	O(gpio_v2_line_request, fd);
	S(gpio_v2_line_values);
	O(gpio_v2_line_values, mask);
	S(gpio_v2_line_event);
	O(gpio_v2_line_event, id);
	O(gpio_v2_line_event, offset);
	O(gpio_v2_line_event, seqno);
	O(gpio_v2_line_event, line_seqno);

	/* I2C (linux/i2c-dev.h, linux/i2c.h) */
	N(I2C_SLAVE);
	N(I2C_FUNCS);
	N(I2C_RDWR);
	N(I2C_SMBUS);
	N(I2C_M_RD);
	N(I2C_FUNC_I2C);
	N(I2C_FUNC_SMBUS_QUICK);
	N(I2C_FUNC_SMBUS_READ_BYTE);
	N(I2C_FUNC_SMBUS_WRITE_BYTE);
	N(I2C_FUNC_SMBUS_READ_BYTE_DATA);
	N(I2C_FUNC_SMBUS_WRITE_BYTE_DATA);
	N(I2C_FUNC_SMBUS_READ_WORD_DATA);
	N(I2C_FUNC_SMBUS_WRITE_WORD_DATA);
	N(I2C_FUNC_SMBUS_READ_I2C_BLOCK);
	N(I2C_FUNC_SMBUS_WRITE_I2C_BLOCK);
	N(I2C_SMBUS_READ);
	N(I2C_SMBUS_WRITE);
	N(I2C_SMBUS_QUICK);
	N(I2C_SMBUS_BYTE);
	N(I2C_SMBUS_BYTE_DATA);
	N(I2C_SMBUS_WORD_DATA);
	N(I2C_SMBUS_I2C_BLOCK_DATA);
	N(I2C_SMBUS_BLOCK_MAX);
	S(i2c_msg);
	O(i2c_msg, flags);
	O(i2c_msg, len);
	O(i2c_msg, buf);
	S(i2c_rdwr_ioctl_data);
	O(i2c_rdwr_ioctl_data, nmsgs);
	S(i2c_smbus_ioctl_data);
	O(i2c_smbus_ioctl_data, command);
	O(i2c_smbus_ioctl_data, size);
	O(i2c_smbus_ioctl_data, data);
	printf("sizeof i2c_smbus_data %zu\n", sizeof(union i2c_smbus_data));

	/* spidev (linux/spi/spidev.h) */
	N(SPI_IOC_MESSAGE(1));
	N(SPI_IOC_MESSAGE(2));
	N(SPI_IOC_WR_MODE);
	N(SPI_IOC_WR_BITS_PER_WORD);
	N(SPI_IOC_WR_MAX_SPEED_HZ);
	N(SPI_IOC_WR_MODE32);
	S(spi_ioc_transfer);
	O(spi_ioc_transfer, rx_buf);
	O(spi_ioc_transfer, len);
	O(spi_ioc_transfer, speed_hz);
	O(spi_ioc_transfer, delay_usecs);
	O(spi_ioc_transfer, bits_per_word);
	O(spi_ioc_transfer, cs_change);

	/* a tty (asm-generic/termbits.h, asm-generic/ioctls.h: AArch64's) */
	N(TCGETS);
	N(TCSETS);
	N(TCFLSH);
	N(TIOCGPTN);
	N(TIOCSPTLCK);
	S(termios);
	O(termios, c_oflag);
	O(termios, c_cflag);
	O(termios, c_lflag);
	O(termios, c_line);
	O(termios, c_cc);
	N(VTIME);
	N(VMIN);
	N(IGNBRK);
	N(BRKINT);
	N(PARMRK);
	N(ISTRIP);
	N(INLCR);
	N(IGNCR);
	N(ICRNL);
	N(IXON);
	N(OPOST);
	N(ECHO);
	N(ECHONL);
	N(ICANON);
	N(ISIG);
	N(IEXTEN);
	N(CSIZE);
	N(CS8);
	N(CSTOPB);
	N(PARENB);
	N(CREAD);
	N(CLOCAL);
	N(CBAUD);
	N(B9600);
	N(B19200);
	N(B38400);
	N(B57600);
	N(B115200);
	N(B230400);
	N(B460800);
	N(B921600);
	return 0;
}
