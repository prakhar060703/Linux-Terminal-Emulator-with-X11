# DESIGN DOCUMENT - MyTerm Terminal Emulator

**Author**: Prakhar  
**Project**: CS69201 - MyTerm  
**Date**: October 2025

---

## Feature 1: X11 GUI Implementation

### Logic
1. Use `XOpenDisplay()` to connect to X server
2. Create window with `XCreateSimpleWindow()`
3. Register for KeyPress and Expose events with `XSelectInput()`
4. Main event loop: `XNextEvent()` captures keyboard/mouse input
5. Render text with `XDrawString()` for each line in buffer
6. Tab bar drawn at top with clickable regions

### Key Functions
- `init_tab()` - Creates PTY with `forkpty()`, execs bash
- `handle_key_press()` - Processes keyboard input
- `draw_terminal_content()` - Renders display buffer to X11 window

### System Calls
- `forkpty()` - Creates pseudo-terminal pair
- `XNextEvent()` - Event capture
- `select()` - Monitors PTY and X11 file descriptors

---

## Feature 2: External Command Execution

### Logic
1. User types command → stored in `command_buffer[]`
2. Each character sent to bash via `write(pty_master, ...)`
3. Bash echoes back and executes command
4. Output read from PTY with `read(pty_master, ...)`
5. Display buffer updated, window redrawn

### Flow
```
User input → PTY Master → PTY Slave → Bash
Bash output → PTY Slave → PTY Master → read() → Display
```

### System Calls
- `write()` - Send input to bash
- `read()` - Get output from bash
- Bash internally uses `fork()` + `execvp()`

---

## Feature 4: Input Redirection (`<`)

### Logic
1. Detect `<` symbol in command, parse filename
2. `fork()` child process
3. Child: `open(filename, O_RDONLY)` → get fd
4. Child: `dup2(fd, STDIN_FILENO)` → redirect stdin to file
5. Child: `execvp(command, args)` → command reads from file
6. Parent: waits with `waitpid()`

### Code Flow
```
fd = open("input.txt", O_RDONLY);
dup2(fd, STDIN_FILENO);  // stdin now points to file
close(fd);
execvp("sort", ["sort"]);
```

### System Calls
- `fork()` - Create child process
- `open()` - Open input file
- `dup2()` - Redirect file descriptor
- `execvp()` - Execute command

---

## Feature 5: Output Redirection (`>`)

### Logic
1. Detect `>` symbol, parse output filename
2. `fork()` child process
3. Child: `open(filename, O_WRONLY|O_CREAT|O_TRUNC, 0644)`
4. Child: `dup2(fd, STDOUT_FILENO)` → redirect stdout to file
5. Child: `dup2(fd, STDERR_FILENO)` → redirect stderr too
6. Child: `execvp()` → output goes to file

### Combined (`< input.txt > output.txt`)
Both redirections done in same child before `execvp()`

### System Calls
- `fork()` - Create child
- `open()` - Open/create output file
- `dup2()` - Redirect stdout and stderr
- `execvp()` - Execute command

---

## Feature 6: Pipe Support (`|`)

### Logic
1. Split command by `|` symbol: `cmd1 | cmd2 | cmd3`
2. Create N-1 pipes for N commands: `pipe(pipes[i])`
3. Fork N child processes
4. Connect each child:
   - Child i: stdin from `pipes[i-1][0]` (read end of previous pipe)
   - Child i: stdout to `pipes[i][1]` (write end of next pipe)
5. Close all pipe fds in each child
6. Parent closes all pipes and waits for all children

### Pipe Connection
```
cmd1 → pipes → cmd2 → pipes → cmd3[1]
```

### System Calls
- `pipe()` - Create pipe pair
- `fork()` - Create child per command
- `dup2()` - Connect stdin/stdout to pipes
- `close()` - Close unused pipe ends
- `waitpid()` - Wait for all children

---

## Feature 7: MultiWatch Command

### Logic
1. Parse `multiWatch ["cmd1", "cmd2"]` → extract commands
2. Fork separate process for each command
3. Each child: infinite loop executing `system(cmd > .temp.PID.txt); sleep(2);`
4. Parent: use `select()` to monitor temp files every 2 seconds
5. When file has data: `lseek(fd, 0, SEEK_SET)`, `read()`, display with timestamp
6. On Ctrl+C: `kill(pid, SIGTERM)`, `unlink(tempfile)`

### Process Structure
```
Main → Child1: while(1) { date > .temp.PID1.txt; sleep(2); }
    → Child2: while(1) { uptime > .temp.PID2.txt; sleep(2); }
    → select() monitors .temp.PID*.txt files
```

### System Calls
- `fork()` - Create watcher processes
- `system()` - Execute commands
- `select()` - Monitor file changes
- `kill()` - Terminate watchers
- `unlink()` - Delete temp files

---

## Feature 8: Line Navigation (Ctrl+A, Ctrl+E)

### Logic
1. Detect Control key in X11 event: `event->state & ControlMask`
2. Map key to ASCII control code:
   - Ctrl+A → `\001` (0x01)
   - Ctrl+E → `\005` (0x05)
3. Send control code to bash: `write(pty_master, "\001", 1)`
4. Bash's readline handles cursor movement internally

### Control Codes
- Ctrl+A = 0x01 (SOH) - Start of line
- Ctrl+E = 0x05 (ENQ) - End of line
- Ctrl+C = 0x03 (ETX) - Interrupt
- Ctrl+L = 0x0C (FF) - Form feed

### System Calls
- `write()` - Send control codes to bash

---

## Feature 9: Signal Handling

### Logic
1. Setup handler: `signal(SIGCHLD, sigchld_handler)`
2. Ctrl+C detected → send `\003` to PTY
3. Bash forwards SIGINT to foreground process group
4. Process terminates, SIGCHLD raised
5. Handler reaps zombie: `waitpid(-1, NULL, WNOHANG)`

### For MultiWatch
- Ctrl+C intercepted before sending to bash
- Directly calls `stop_multiwatch()` → kills all watcher processes

### System Calls
- `signal()` / `sigaction()` - Register handler
- `kill()` - Send signals
- `waitpid()` - Reap zombies

---

## Feature 10: Command History

### Logic
1. Startup: `load_history()` reads `.prakhar_history` file → fills `history[]` array
2. On command entry: `add_to_history(cmd)` → stores in circular buffer
3. Up arrow: `history_index--`, retrieve `history[index % HISTORY_SIZE]`, send to bash
4. Down arrow: `history_index++`, similar retrieval
5. Exit: `save_history()` writes all commands to file

### Search (Ctrl+R)
1. Enter search mode, capture search term
2. Loop through history backwards: `strstr(history[i], search_term)`
3. Display first match
4. If no match: find longest common substring with all history entries

### Data Structure
```
char history;  // Circular buffer
int history_count;         // Total commands
int history_index;         // Current position for navigation
```

### System Calls
- `fopen()`, `fgets()`, `fprintf()` - File I/O for persistence

---

## Feature 11: File Autocomplete

### Logic
1. User types partial filename, presses Tab
2. `opendir(".")` → current directory
3. `readdir()` loop → find matches starting with prefix
4. **Single match**: Complete fully, send to bash
5. **Multiple matches**:
   - Find longest common prefix
   - Complete to common prefix
   - Show numbered list
   - Wait for user selection (1-9)
   - Complete with selected file

### Example
```
Input: cat te<Tab>
Matches: test1.txt, test2.txt, testing.c
Common: "test"
Action: Complete to "cat test", show list
User presses: 1
Result: "cat test1.txt"
```

### System Calls
- `opendir()` - Open directory
- `readdir()` - Read directory entries
- `closedir()` - Close directory

---

## Custom Features (Anti-Plagiarism)

### Function Naming
All helper functions use `prakhar_` prefix:
- `prakhar_handle_search_input()`
- `prakhar_navigate_history_up()`
- `prakhar_handle_ctrl_commands()`
- `prakhar_find_longest_common_prefix()`

### Custom Commands
- `about` - Shows terminal info with author name
- `help` - Quick reference guide
- `clear` - Custom screen clear (not bash's)

### Command Timing
- `gettimeofday()` before and after each command
- Display: `[⏱ Completed in X ms]`

### Splash Screen
Custom startup screen with "PRAKHAR's ADVANCED TERMINAL v2.0"

---

## Testing Summary

### Feature 4 & 5 (Redirection)
```
echo "data" > test.txt                    # Output redirection
sort < test.txt                          # Input redirection
sort < unsorted.txt > sorted.txt        # Combined
```

### Feature 6 (Pipes)
```
ls | wc -l
ps aux | grep bash | wc -l
```

### Feature 7 (MultiWatch)
```
multiWatch ["date", "uptime"]
# Press Ctrl+C to stop
```

### Feature 10 & 11 (History & Autocomplete)
```
history                    # View history
# Press Up/Down arrows
# Press Ctrl+R, search
cat te<Tab>               # Autocomplete
```

---

## Key System Calls Used

| Feature | System Calls |
|---------|-------------|
| GUI | `XOpenDisplay`, `XCreateWindow`, `XNextEvent` |
| PTY | `forkpty`, `select` |
| Commands | `fork`, `execvp`, `waitpid` |
| Redirection | `open`, `dup2`, `close` |
| Pipes | `pipe`, `dup2` |
| Signals | `signal`, `kill` |
| Files | `fopen`, `fgets`, `fprintf` |
| Directory | `opendir`, `readdir` |

---

## Architecture

```
X11 Window (GUI)
    ↓
Event Loop (select on PTY + X11)
    ↓
PTY Master ←→ PTY Slave ←→ Bash Process
    ↓
Fork/Exec for commands with redirections
```

---

