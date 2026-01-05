# MyTerm - Prakhar's Terminal Emulator

**Author**: Prakhar  
**Course**: CS69201 Computing Lab  
**Project**: MyTerm - Custom Terminal with X11 GUI

---

## Dependencies

### Required Libraries
- **X11 development libraries** - For GUI window management
- **libutil/libbsd** - For PTY (pseudo-terminal) support
- **GCC compiler** - With C99 standard support

### Install Dependencies

**Ubuntu/Debian:**
```
sudo apt-get update
sudo apt-get install libx11-dev build-essential
```

**Fedora/RHEL/CentOS:**
```
sudo dnf install libX11-devel gcc make
```

**Arch Linux:**
```
sudo pacman -S libx11 base-devel
```

---

## Compilation

### Compile Command
```
gcc -Wall -Wextra -std=c99 -D_XOPEN_SOURCE=600 -o prakhar_terminal myterm.c -lX11 -lutil -Wno-format-truncation
```

### Compilation Flags Explained
- `-Wall -Wextra` - Enable all compiler warnings
- `-std=c99` - Use C99 language standard
- `-D_XOPEN_SOURCE=600` - Enable POSIX/XSI extensions for PTY functions
- `-o prakhar_terminal` - Name of output executable
- `myterm.c` - Source code file
- `-lX11` - Link against X11 library
- `-lutil` - Link against PTY utility library
- `-Wno-format-truncation` - Suppress format truncation warnings

### Verify Compilation
```
ls -l prakhar_terminal
```
If compilation is successful, you'll see the executable file.

---

## Running the Terminal

### Start the Terminal
```
./prakhar_terminal
```

### Run with X11 Display (if needed)
```
export DISPLAY=:0
./prakhar_terminal
```

### Make Executable (if permission error)
```
chmod +x prakhar_terminal
./prakhar_terminal
```

---

## Troubleshooting

### Error: "Cannot open X display"
**Solution:**
```
export DISPLAY=:0
xhost +local:
./prakhar_terminal
```

### Error: "libX11.so: cannot open shared object file"
**Solution:** Install X11 development libraries:
```
sudo apt-get install libx11-dev
```

### Error: "undefined reference to forkpty"
**Solution:** Ensure `-lutil` is included in compilation command.

### Compilation Warnings
Minor warnings can be ignored. The executable will still work correctly.

---

## File Structure
```
project_directory/
├── myterm.c              # Source code
├── prakhar_terminal      # Compiled executable
├── README.md            # This file
└── .prakhar_history     # Auto-generated history file
```

---

## Additional Notes
- Terminal requires X11 window system (standard on most Linux desktop environments)
- Runs on Linux with X11 support
- History file `.prakhar_history` is created automatically in current directory
- Close terminal with Escape key or close window
