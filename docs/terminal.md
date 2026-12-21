# Terminal guide

## Connections and saved profiles

Open **Session → Connect…** to start a connection. Use **Session → Save Session**
to keep its settings and **Session → Open saved session** to open it again.
Each tab can use its own profile, theme, and terminal settings. Use
**Session → Duplicate Session** to open another connection with the same
settings.

In the connection dialog, use **Session → Saved Sessions → Export Profile…**
and **Import Profile…** to move profiles between workstations. Exports omit
credentials, session variables, and startup script contents. If the profile
refers to local scripts or certificate files, the import lists those paths
so you can attach the files on the destination workstation.

The connection dialog also lets you choose the display size and EBCDIC code
page. See [the code page list](../src/core/codepage.cpp) for supported encodings.

### IBM i LAN and HMC consoles

Configure the LAN or HMC console for your system in IBM i Access Client
Solutions (ACS) 1.1.9.5 or later. In 5250ng, choose **File → IBM i Console…**, enter the ACS
system name, and select `acsbundle.jar` from your ACS installation. Java must
be on your PATH or available under `JAVA_HOME`.

The console opens in ACS, where you use LAN Service Tools credentials or sign
in to the HMC and select a partition. 5250ng remembers the bundle path and
system name for later launches. [IBM console setup](https://www.ibm.com/support/pages/ibm-i-access-acs-getting-started#9.1.18)

### Kerberos single sign-on

In **Connect… → Connection → Sign-on**, choose **Sign on with Kerberos (IBM i EIM)**.
Use the IBM i hostname registered for its `krbsvr400` service, enable TLS, and
leave certificate verification enabled. If the host uses a private CA, attach
the CA certificate in the profile. IBM i Network Authentication Service and
Enterprise Identity Mapping must already be configured.

The session uses your current Windows Kerberos logon or your macOS or Linux
Kerberos credential cache. Obtain or renew your credentials through your
organization's sign-in process before connecting. Linux source builds need the
GSSAPI development package, such as `libkrb5-dev` on Ubuntu, at configure time.

### Command-line launch

```bash
5250ng --host as400.example.com
5250ng --host as400.example.com --tls
5250ng --load-session-from-name "My IBM i"
5250ng --load-session-from-file profile.json
```

Use `--port` to override the default of 23 for plain TN5250 or 992 with TLS.
Run `5250ng --help` for all options. From a source build, use the executable
under `build/bin/`.

## IBM i spooled files

Use **File → Browse IBM i Spooled Files…** and enter an IBM i Access ODBC data
source, your credentials, and the library and name of the output queue. The
data source determines the host and its transport settings. Qt's ODBC driver
must be available. On Ubuntu, install `libqt6sql6-odbc` as well as the IBM i
Access ODBC driver.
Use a driver built for your platform. IBM's Linux packages cover amd64 and
ppc64el. The macOS DMG includes Qt ODBC and unixODBC. Install IBM's driver
separately. Set `ODBCSYSINI` to the configuration directory when it differs
from Homebrew's default.

Choose a file by name, number, and qualified job. **Preview** reads the first
part of its text and **Save as Text…** downloads all its records as UTF-8. The
host must provide `QSYS2.OUTPUT_QUEUE_ENTRIES` and `SYSTOOLS.SPOOLED_FILE_DATA`
and authorize your profile for the queue and file. The text service handles
print data that IBM i can copy to database records, including SCS and LINE.
[IBM spool file data](https://www.ibm.com/docs/en/i/7.4.0?topic=services-spooled-file-data-table-function)

## Db2 for i spreadsheets

Choose **File → Transfer Db2 Spreadsheet…** to download a table to an
OpenDocument spreadsheet (`.ods`) or append spreadsheet rows to a table. Enter
an IBM i ODBC data source and the Db2 schema and table names. The same driver
requirements as the spool browser apply. The selected Db2 table must allow the
requested read or insert, and uploads need a table configured for transactions.

Downloads write the table's column names in the first row and store values as
text to preserve leading zeros and exact decimal strings. For uploads, the
first row of the first sheet names the target columns. Replace formulas with
values before uploading. Empty cells bind as SQL NULL. If Db2 rejects a row,
the dialog identifies the spreadsheet row and rolls back the batch. The
transfer supports up to one million cells and 64 MiB of spreadsheet XML.

## Barcode entry

Place the cursor in the destination field and choose **Tools → Scan Barcode…**.
Choose a camera or a serial scanner, then choose whether the scan stays in
the field, presses Tab, or sends Enter. Terminal field restrictions still
apply. A host field configured for auto-enter submits when filled.

For a serial scanner, use USB virtual COM or RS-232 mode with UTF-8 or ASCII
output and a CR or LF suffix. Select the baud rate configured on the scanner.
The serial connection uses 8 data bits, no parity, and one stop bit. A scanner
in keyboard-wedge mode can still type directly into the terminal.

## Themes and navigation

Switch terminal themes from **Session → Theme**. In **Settings → Appearance →
Terminal**, preview or edit colors, fonts, background images, and CRT effects
such as scanlines, phosphor bloom, and an edge vignette. Use **Export…** and
**Import…** in the theme editor to share `.5250theme` files.

The default is `ibm_infowindow_ii`. The built-in theme IDs work with
`--theme` when rendering captures and with the [MCP capture tools](mcp.md#capture-and-theme-tools).

| Theme ID | Style |
| --- | --- |
| `amber_phosphor` | Amber CRT |
| `blue_terminal` | Blue on black |
| `classic_white` | White terminal |
| `dracula` | Dark with purple and red accents |
| `high_contrast` | High-contrast palette |
| `ibm_3179` | IBM 3179 color display |
| `ibm_infowindow_ii` | IBM InfoWindow II 3488 |
| `matrix` | Green on black |
| `modern_dark` | Contemporary dark palette |
| `monokai` | Monokai palette |
| `nord` | Cool blue-gray palette |
| `solarized_dark` | Solarized dark palette |

Enable **View → Hotspots** to click items such as `F3=Exit`, menu options,
and URLs. Terminal overlays can show cursor rules, protected fields, input
fields, and the cell grid.

To revisit earlier screens, choose **View → History Back** or **History
Forward**. **Export History…** saves the active tab's history as JSON.
**Import History…** replaces the active tab's history with the imported screens.

## Macros and printing

Choose **Scripts → Record** to start and stop recording keystrokes and
delays. Save the recording as an editable `.5250script` file. To play it
back, open **Scripts → Scripts**, select the recording, and choose **Run**.
On another installation, use **Scripts → Import Script…** to add it.
See the [5250script reference](5250script.md) for the language and examples.

Use **File → Print Screen…** to print the terminal screen. Use **File →
New Printer Session** to receive host print jobs. A printer session can
preview jobs, save them as text or PDF, or send them to a system printer.

## Screenshots, PCAP, and video

- **Tools → Take a Screenshot** saves the terminal as a PNG.
- **Session → Record Session to PCAP…** captures TN5250 traffic. Choose
  the action again to stop recording.
- **Session → Replay Session from PCAP…** replays a TN5250 stream from a
  `.pcap` or `.pcapng` file using the capture's timing. You can also launch
  with `5250ng --replay-pcap session.pcapng`.
- **Session → Record Session to Video…** records the terminal to MP4 or WebM.
  Choose the action again to stop and save. Disconnecting or closing the
  tab also saves the recording.

Video recording and rendering use [FFmpeg](https://ffmpeg.org/download.html)
on `PATH` with `libx264` for MP4 or `libvpx-vp9` for WebM. Captures and
recordings can contain sensitive session data.

### Render a PCAP capture to video

Open **Session → Render PCAP to Video…**, select the capture and stream,
then choose the destination, format, dimensions, and theme. The same
renderer runs from the command line without a display.

```bash
5250ng --render-pcap session.pcapng --output session.mp4 \
  --width 1280 --height 720 --stream 1 --max-idle 5 --theme amber_phosphor
```

The first stream is `1`. The default resolution is 1280 × 720. The video
follows the capture's timing. Use `--max-idle` to shorten pauses to the
given number of seconds.

## Host-requested PC commands (STRPCCMD)

Set the policy for a trusted host in its connection profile under
**Connection → PC Commands**.

| Policy | What 5250ng does |
|---|---|
| Deny silently | Refuses the request. |
| Deny and alert (default) | Refuses the request and shows the attempted command. |
| Allow with confirmation | Shows the command and asks for approval before launching it. |
| Allow without prompting | Gives the host permission to launch programs under your local account without asking. This option is insecure. |

IBM i CL normally converts an unquoted `PCCMD` value to uppercase. Put
apostrophes around the value to preserve its case. Enter the apostrophes
yourself in the F4 prompter.

```text
STRPCCMD PCCMD('date') PAUSE(*NO)
STRPCCMD PCCMD(date) PAUSE(*NO)
```

The first form sends `date` to 5250ng. The second sends `DATE`. 5250ng
preserves the case it receives. Executable lookup typically distinguishes
case on Linux and on case-sensitive macOS volumes. Windows lookup usually
ignores case.

5250ng splits the received value into a program and arguments on whitespace.
Use double quotes around an argument that contains spaces, inside the CL
apostrophes, as in `PCCMD('viewer "My Report.txt"')`. An unmatched double quote
refuses the request. 5250ng launches the program directly, so shell operators
are passed as arguments.

See IBM’s [STRPCCMD reference](https://www.ibm.com/docs/en/i/7.5.0?topic=ssw_ibm_i_75%2Fcl%2Fstrpccmd.html)
and [CL character-string rules](https://www.ibm.com/docs/en/i/7.4.0?topic=values-character-strings).

## Logs and diagnostics

For per-session logs, turn on **Tools → Session Logging** and choose a
verbosity level under **Tools → Session Log Detail**. Open
**Session → View Session Logs** to inspect the resulting logs.

Collect an application diagnostic log when filing a bug report.

1. Turn on **Help → Enable Debug Logging**.
2. Reproduce the problem.
3. Choose **Help → Save Diagnostic Log…** and attach the saved log to your report.

**Help → Show Log Folder** opens the folder containing `tn5250.log`.
On macOS this folder is `~/Library/Application Support/5250ng/5250ng/`.
Starting 5250ng with `--debug` also enables debug logging. MCP clients can
use `set_debug_logging` and `get_logs`.
