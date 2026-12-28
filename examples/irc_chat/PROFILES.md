# Saved networks and sign-in

Open Gyr IRC without command-line arguments. **Remember network, open chats and preferences** is checked for a new network. Clear it for a temporary connection. Passing a host and nickname on the command line starts a separate, temporary session and leaves the saved workspace alone.

## Returning to a session

Enter one channel or a comma-separated list such as `#gyr, #help` in **Auto-join**. Successful joins become part of the list. Leaving a channel, being kicked or receiving a join refusal removes it. **Edit** shows the current list, including pending joins. A list too long for the text field is preserved when the field is left blank.

The next launch restores saved networks, the selected network and chat, open channels and private conversation names, unread and mention counts, read markers, server history checkpoints, appearance, per-network notification and typing settings, member panel visibility, filters, and history preferences. A deliberately disconnected network stays offline. Select **Reconnect** to start it again.

**Save local history** is a separate choice. Without it, local message bodies disappear on quit. A server with IRCv3 history support can supply messages missed since the saved checkpoint. Only enable the local archive if you want a plaintext copy on disk.

## Passwords

SASL sign-in requires verified TLS. **Save SASL password in OS keychain** is off by default. Without it, enter the password on each launch via **Reconnect** or **Edit**. If a password cannot be loaded, the network stays offline until you sign in.

- macOS uses the system Keychain.
- Windows uses Credential Manager.
- Linux needs libsecret 0.19 or later, GLib and an available Secret Service provider.

The operating system can prompt for access. Startup loads and explicit credential changes use the synchronous native APIs. To reuse a saved password during an edit, keep the same server, TLS port and SASL account and leave the password field empty. Entering a new password replaces the saved value when you choose **Connect**. To stop saving, uncheck the keychain option and re-enter your password for this session. Changing account or server, disabling password storage, or removing the network deletes its old keychain entry. A failed operation is reported without writing a password to disk.

## Local files

The versioned JSON profile is stored in `~/.gyr-irc/profiles.json`. It includes network metadata, SASL account names, conversation names, filters and a public identifier for each saved credential. Service chats ending in `Serv`, passwords, messages, drafts, outgoing queues and command history are excluded. Saving uses an atomic replacement, private POSIX permissions and the user directory's inherited permissions on Windows. The client coalesces updates during activity and saves once more at shutdown.

**Remove network** removes the saved entry and its associated keychain password. Existing local history files are managed separately. If the profile file is unreadable, malformed, too large or from an unsupported version, the client leaves it untouched and disables profile saving for that session.
