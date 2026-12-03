# JMX Exam Buttons

Small VS Code extension used on JMX exam kiosks. It adds buttons for the
common `jmx` commands so students do not have to type `-q` or `-f` arguments
by hand.

- **Start** (status bar) prompts for a student ID and starts a new exam
  session.
- **Submit** (editor title bar and status bar) submits the active file using a
  path relative to the opened `exam_workspace` folder.
- **Recent**, **Best**, and **Submit** prompt for a question ID.
- **Questions**, **Stats**, and **End** run their matching `jmx` commands.
- Command output is shown in a persistent `JMX` terminal tab.

The extension does not talk to the network or the daemon directly. It only
spawns the installed `/usr/local/bin/jmx` CLI with an argument array.

## Building the VSIX

```bash
./build-vsix.sh
```

The default output is `../packaging/jmx-buttons.vsix`. The release workflow
runs this script before building the `jmxsetup` Debian package.
