# Reading and appearance

Choose **Appearance** in the network sidebar. Changes apply immediately to this network. **System** follows the desktop’s light or dark setting. **Dark**, **Light**, **Midnight** and **Paper** keep their own palettes when you change the desktop setting.

- **Smaller** and **Larger** change message text from 11 to 24 points. Names, timestamps and controls keep their normal sizes. The default is 14 points.
- Choose an accent with the hue strip and color square. The preview shows the color used for names, links and buttons. If the chosen accent is hard to distinguish from the background or controls, the theme’s accent takes its place. System high contrast overrides custom colors.
- **Restore defaults** resets this network to System, 14 points and its default accent. **Done** closes the panel. Saved profiles retain the scheme, size and accent.

## Links

Click an underlined HTTP or HTTPS address to review the host and full address. Only **Open link** hands the address to your default browser. **Cancel** returns to the conversation. You can also drag across the text to select and copy it without opening a browser.

The client accepts absolute ASCII web addresses with a host. It rejects embedded login details, malformed escapes and invalid numeric ports. Other schemes remain text. It does not retrieve previews or automatically contact sites mentioned in chat.

## IRC formatting

Messages support bold, italic, underline, strikethrough, reverse video, decimal IRC colors and six-digit RGB colors. A message containing monospace text uses the fixed-width font for the whole paragraph and highlights the code span. High contrast and low-contrast color combinations can override sender colors.

The transcript retains up to eight styled runs per message. Further runs remain readable as plain text. Formatting and links share a limit of 1,024 spans per frame. A drag selection can cross colors, style changes and line wraps. Search, copy and local archives use the visible text without IRC controls. Links are recognized again when you load archived messages. Sender formatting is transient.

Applications can iterate `irc.format.runs(text)` with `.next()` to receive borrowed text and style flags. Foreground and background are RGB integers or `format.DEFAULT_COLOR`. The iterator leaves reverse video as a flag so each renderer can choose its own default colors.
