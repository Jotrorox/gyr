// mote: check --host linux-aarch64
// hal.linux's ioctl numbers, struct sizes and field offsets, and flags
// (docs/hal_linux.md §2), printed from the HAL's own constants and its c
// structs as the compiler lays them out, in the format of uapi.c, which
// prints the same names from the kernel's uapi headers: run.sh runs this
// (in MOTE_CONTAINER, or natively) and compares it with uapi.txt, the
// output uapi.c gave (uapi.sh makes it again where a Linux C compiler is).
// So a request number or a layout that differs from the kernel's fails the
// suite, the spidev's included, which no kernel module simulates.
use fmt.sink
use hal.host
use hal.linux.gpio
use hal.linux.i2c
use hal.linux.spi
use hal.linux.tty
use os.stdio

fn num(name: &[u8], v: u64) {
    var out = stdio.stdout()
    let _ = sink.print(&mut out, "{} {}\n", name, v)
}

fn size(name: &[u8], v: usize) {
    var out = stdio.stdout()
    let _ = sink.print(&mut out, "sizeof {} {}\n", name, v)
}

fn off(name: &[u8], v: usize) {
    var out = stdio.stdout()
    let _ = sink.print(&mut out, "offsetof {} {}\n", name, v)
}

fn baud(b: u32) -> u64 {
    match tty.baud_bits(b) {
        Ok(v) => v as u64,
        Err(_) => 0,
    }
}

const LA: gpio.LineAttribute = gpio.LineAttribute { id: 0, padding: 0, value: 0 }
const CA: gpio.ConfigAttribute = gpio.ConfigAttribute { attr: LA, mask: 0 }
const LC: gpio.LineConfig = gpio.LineConfig { flags: 0, num_attrs: 0, padding: [0; 5], attrs: [CA; 10] }

fn main() {
    let ci: [gpio.ChipInfo; 2] = [gpio.ChipInfo { name: [0; 32], label: [0; 32], lines: 0 }; 2]
    let la: [gpio.LineAttribute; 2] = [LA; 2]
    let ca: [gpio.ConfigAttribute; 2] = [CA; 2]
    let lc: [gpio.LineConfig; 2] = [LC; 2]
    let lr: [gpio.LineRequest; 2] = [gpio.LineRequest {
        offsets: [0; 64],
        consumer: [0; 32],
        config: LC,
        num_lines: 0,
        event_buffer_size: 0,
        padding: [0; 5],
        fd: 0,
    }; 2]
    let lv: [gpio.LineValues; 2] = [gpio.LineValues { bits: 0, mask: 0 }; 2]
    let le: [gpio.LineEvent; 2] = [gpio.LineEvent { timestamp_ns: 0, id: 0, offset: 0, seqno: 0, line_seqno: 0, padding: [0; 6] }; 2]
    let im: [i2c.Msg; 2] = [i2c.Msg { addr: 0, flags: 0, len: 0, buf: 0 }; 2]
    let rd: [i2c.RdwrData; 2] = [i2c.RdwrData { msgs: 0, nmsgs: 0 }; 2]
    let sd: [i2c.SmbusData; 2] = [i2c.SmbusData { read_write: 0, command: 0, size: 0, data: 0 }; 2]
    let sb: [i2c.SmbusBlock; 2] = [i2c.SmbusBlock { block: [0; 34] }; 2]
    let st: [spi.Transfer; 2] = [spi.Transfer {
        tx_buf: 0,
        rx_buf: 0,
        len: 0,
        speed_hz: 0,
        delay_usecs: 0,
        bits_per_word: 0,
        cs_change: 0,
        tx_nbits: 0,
        rx_nbits: 0,
        word_delay_usecs: 0,
        pad: 0,
    }; 2]
    let tm: [tty.Termios; 2] = [tty.Termios { iflag: 0, oflag: 0, cflag: 0, lflag: 0, line: 0, cc: [0; 19] }; 2]
    num("GPIO_GET_CHIPINFO_IOCTL", gpio.GET_CHIPINFO)
    num("GPIO_V2_GET_LINE_IOCTL", gpio.GET_LINE)
    num("GPIO_V2_LINE_SET_CONFIG_IOCTL", gpio.SET_CONFIG)
    num("GPIO_V2_LINE_GET_VALUES_IOCTL", gpio.GET_VALUES)
    num("GPIO_V2_LINE_SET_VALUES_IOCTL", gpio.SET_VALUES)
    num("GPIO_MAX_NAME_SIZE", ci[0].name.len() as u64)
    num("GPIO_V2_LINES_MAX", lr[0].offsets.len() as u64)
    num("GPIO_V2_LINE_NUM_ATTRS_MAX", lr[0].config.attrs.len() as u64)
    num("GPIO_V2_LINE_FLAG_ACTIVE_LOW", gpio.FLAG_ACTIVE_LOW)
    num("GPIO_V2_LINE_FLAG_INPUT", gpio.FLAG_INPUT)
    num("GPIO_V2_LINE_FLAG_OUTPUT", gpio.FLAG_OUTPUT)
    num("GPIO_V2_LINE_FLAG_EDGE_RISING", gpio.FLAG_EDGE_RISING)
    num("GPIO_V2_LINE_FLAG_EDGE_FALLING", gpio.FLAG_EDGE_FALLING)
    num("GPIO_V2_LINE_FLAG_OPEN_DRAIN", gpio.FLAG_OPEN_DRAIN)
    num("GPIO_V2_LINE_FLAG_BIAS_PULL_UP", gpio.FLAG_BIAS_PULL_UP)
    num("GPIO_V2_LINE_FLAG_BIAS_PULL_DOWN", gpio.FLAG_BIAS_PULL_DOWN)
    num("GPIO_V2_LINE_FLAG_BIAS_DISABLED", gpio.FLAG_BIAS_DISABLED)
    num("GPIO_V2_LINE_ATTR_ID_OUTPUT_VALUES", gpio.ATTR_OUTPUT_VALUES as u64)
    num("GPIO_V2_LINE_EVENT_RISING_EDGE", gpio.EVENT_RISING as u64)
    num("GPIO_V2_LINE_EVENT_FALLING_EDGE", gpio.EVENT_FALLING as u64)
    size("gpiochip_info", host.addr_of(&ci[1]) - host.addr_of(&ci[0]))
    off("gpiochip_info.lines", host.addr_of(&ci[0].lines) - host.addr_of(&ci[0]))
    size("gpio_v2_line_attribute", host.addr_of(&la[1]) - host.addr_of(&la[0]))
    off("gpio_v2_line_attribute.values", host.addr_of(&la[0].value) - host.addr_of(&la[0]))
    size("gpio_v2_line_config_attribute", host.addr_of(&ca[1]) - host.addr_of(&ca[0]))
    off("gpio_v2_line_config_attribute.mask", host.addr_of(&ca[0].mask) - host.addr_of(&ca[0]))
    size("gpio_v2_line_config", host.addr_of(&lc[1]) - host.addr_of(&lc[0]))
    off("gpio_v2_line_config.num_attrs", host.addr_of(&lc[0].num_attrs) - host.addr_of(&lc[0]))
    off("gpio_v2_line_config.attrs", host.addr_of(&lc[0].attrs) - host.addr_of(&lc[0]))
    size("gpio_v2_line_request", host.addr_of(&lr[1]) - host.addr_of(&lr[0]))
    off("gpio_v2_line_request.consumer", host.addr_of(&lr[0].consumer) - host.addr_of(&lr[0]))
    off("gpio_v2_line_request.config", host.addr_of(&lr[0].config) - host.addr_of(&lr[0]))
    off("gpio_v2_line_request.num_lines", host.addr_of(&lr[0].num_lines) - host.addr_of(&lr[0]))
    off("gpio_v2_line_request.event_buffer_size", host.addr_of(&lr[0].event_buffer_size) - host.addr_of(&lr[0]))
    off("gpio_v2_line_request.fd", host.addr_of(&lr[0].fd) - host.addr_of(&lr[0]))
    size("gpio_v2_line_values", host.addr_of(&lv[1]) - host.addr_of(&lv[0]))
    off("gpio_v2_line_values.mask", host.addr_of(&lv[0].mask) - host.addr_of(&lv[0]))
    size("gpio_v2_line_event", host.addr_of(&le[1]) - host.addr_of(&le[0]))
    off("gpio_v2_line_event.id", host.addr_of(&le[0].id) - host.addr_of(&le[0]))
    off("gpio_v2_line_event.offset", host.addr_of(&le[0].offset) - host.addr_of(&le[0]))
    off("gpio_v2_line_event.seqno", host.addr_of(&le[0].seqno) - host.addr_of(&le[0]))
    off("gpio_v2_line_event.line_seqno", host.addr_of(&le[0].line_seqno) - host.addr_of(&le[0]))
    num("I2C_SLAVE", i2c.I2C_SLAVE)
    num("I2C_FUNCS", i2c.I2C_FUNCS)
    num("I2C_RDWR", i2c.I2C_RDWR)
    num("I2C_SMBUS", i2c.I2C_SMBUS)
    num("I2C_M_RD", i2c.M_RD as u64)
    num("I2C_FUNC_I2C", i2c.FUNC_I2C)
    num("I2C_FUNC_SMBUS_QUICK", i2c.FUNC_SMBUS_QUICK)
    num("I2C_FUNC_SMBUS_READ_BYTE", i2c.FUNC_SMBUS_READ_BYTE)
    num("I2C_FUNC_SMBUS_WRITE_BYTE", i2c.FUNC_SMBUS_WRITE_BYTE)
    num("I2C_FUNC_SMBUS_READ_BYTE_DATA", i2c.FUNC_SMBUS_READ_BYTE_DATA)
    num("I2C_FUNC_SMBUS_WRITE_BYTE_DATA", i2c.FUNC_SMBUS_WRITE_BYTE_DATA)
    num("I2C_FUNC_SMBUS_READ_WORD_DATA", i2c.FUNC_SMBUS_READ_WORD_DATA)
    num("I2C_FUNC_SMBUS_WRITE_WORD_DATA", i2c.FUNC_SMBUS_WRITE_WORD_DATA)
    num("I2C_FUNC_SMBUS_READ_I2C_BLOCK", i2c.FUNC_SMBUS_READ_I2C_BLOCK)
    num("I2C_FUNC_SMBUS_WRITE_I2C_BLOCK", i2c.FUNC_SMBUS_WRITE_I2C_BLOCK)
    num("I2C_SMBUS_READ", i2c.SMBUS_READ as u64)
    num("I2C_SMBUS_WRITE", i2c.SMBUS_WRITE as u64)
    num("I2C_SMBUS_QUICK", i2c.SMBUS_QUICK as u64)
    num("I2C_SMBUS_BYTE", i2c.SMBUS_BYTE as u64)
    num("I2C_SMBUS_BYTE_DATA", i2c.SMBUS_BYTE_DATA as u64)
    num("I2C_SMBUS_WORD_DATA", i2c.SMBUS_WORD_DATA as u64)
    num("I2C_SMBUS_I2C_BLOCK_DATA", i2c.SMBUS_I2C_BLOCK_DATA as u64)
    num("I2C_SMBUS_BLOCK_MAX", i2c.SMBUS_BLOCK_MAX as u64)
    size("i2c_msg", host.addr_of(&im[1]) - host.addr_of(&im[0]))
    off("i2c_msg.flags", host.addr_of(&im[0].flags) - host.addr_of(&im[0]))
    off("i2c_msg.len", host.addr_of(&im[0].len) - host.addr_of(&im[0]))
    off("i2c_msg.buf", host.addr_of(&im[0].buf) - host.addr_of(&im[0]))
    size("i2c_rdwr_ioctl_data", host.addr_of(&rd[1]) - host.addr_of(&rd[0]))
    off("i2c_rdwr_ioctl_data.nmsgs", host.addr_of(&rd[0].nmsgs) - host.addr_of(&rd[0]))
    size("i2c_smbus_ioctl_data", host.addr_of(&sd[1]) - host.addr_of(&sd[0]))
    off("i2c_smbus_ioctl_data.command", host.addr_of(&sd[0].command) - host.addr_of(&sd[0]))
    off("i2c_smbus_ioctl_data.size", host.addr_of(&sd[0].size) - host.addr_of(&sd[0]))
    off("i2c_smbus_ioctl_data.data", host.addr_of(&sd[0].data) - host.addr_of(&sd[0]))
    size("i2c_smbus_data", host.addr_of(&sb[1]) - host.addr_of(&sb[0]))
    num("SPI_IOC_MESSAGE(1)", spi.message(1))
    num("SPI_IOC_MESSAGE(2)", spi.message(2))
    num("SPI_IOC_WR_MODE", spi.WR_MODE)
    num("SPI_IOC_WR_BITS_PER_WORD", spi.WR_BITS_PER_WORD)
    num("SPI_IOC_WR_MAX_SPEED_HZ", spi.WR_MAX_SPEED_HZ)
    num("SPI_IOC_WR_MODE32", spi.WR_MODE32)
    size("spi_ioc_transfer", host.addr_of(&st[1]) - host.addr_of(&st[0]))
    off("spi_ioc_transfer.rx_buf", host.addr_of(&st[0].rx_buf) - host.addr_of(&st[0]))
    off("spi_ioc_transfer.len", host.addr_of(&st[0].len) - host.addr_of(&st[0]))
    off("spi_ioc_transfer.speed_hz", host.addr_of(&st[0].speed_hz) - host.addr_of(&st[0]))
    off("spi_ioc_transfer.delay_usecs", host.addr_of(&st[0].delay_usecs) - host.addr_of(&st[0]))
    off("spi_ioc_transfer.bits_per_word", host.addr_of(&st[0].bits_per_word) - host.addr_of(&st[0]))
    off("spi_ioc_transfer.cs_change", host.addr_of(&st[0].cs_change) - host.addr_of(&st[0]))
    num("TCGETS", tty.TCGETS)
    num("TCSETS", tty.TCSETS)
    num("TCFLSH", tty.TCFLSH)
    num("TIOCGPTN", tty.TIOCGPTN)
    num("TIOCSPTLCK", tty.TIOCSPTLCK)
    size("termios", host.addr_of(&tm[1]) - host.addr_of(&tm[0]))
    off("termios.c_oflag", host.addr_of(&tm[0].oflag) - host.addr_of(&tm[0]))
    off("termios.c_cflag", host.addr_of(&tm[0].cflag) - host.addr_of(&tm[0]))
    off("termios.c_lflag", host.addr_of(&tm[0].lflag) - host.addr_of(&tm[0]))
    off("termios.c_line", host.addr_of(&tm[0].line) - host.addr_of(&tm[0]))
    off("termios.c_cc", host.addr_of(&tm[0].cc) - host.addr_of(&tm[0]))
    num("VTIME", tty.VTIME as u64)
    num("VMIN", tty.VMIN as u64)
    num("IGNBRK", tty.IGNBRK as u64)
    num("BRKINT", tty.BRKINT as u64)
    num("PARMRK", tty.PARMRK as u64)
    num("ISTRIP", tty.ISTRIP as u64)
    num("INLCR", tty.INLCR as u64)
    num("IGNCR", tty.IGNCR as u64)
    num("ICRNL", tty.ICRNL as u64)
    num("IXON", tty.IXON as u64)
    num("OPOST", tty.OPOST as u64)
    num("ECHO", tty.ECHO as u64)
    num("ECHONL", tty.ECHONL as u64)
    num("ICANON", tty.ICANON as u64)
    num("ISIG", tty.ISIG as u64)
    num("IEXTEN", tty.IEXTEN as u64)
    num("CSIZE", tty.CSIZE as u64)
    num("CS8", tty.CS8 as u64)
    num("CSTOPB", tty.CSTOPB as u64)
    num("PARENB", tty.PARENB as u64)
    num("CREAD", tty.CREAD as u64)
    num("CLOCAL", tty.CLOCAL as u64)
    num("CBAUD", tty.CBAUD as u64)
    num("B9600", baud(9600))
    num("B19200", baud(19200))
    num("B38400", baud(38400))
    num("B57600", baud(57600))
    num("B115200", baud(115200))
    num("B230400", baud(230400))
    num("B460800", baud(460800))
    num("B921600", baud(921600))
}
