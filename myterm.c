#define _XOPEN_SOURCE 600

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/select.h>
#include <sys/ioctl.h>
#include <sys/wait.h>
#include <termios.h>
#include <pty.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>
#include <X11/keysym.h>
#include <signal.h>
#include <errno.h>
#include <ctype.h>
#include <time.h>
#include <dirent.h> 
#include <sys/time.h> 

#define MAX_TABS 5
#define MAX_LINES 100
#define LINE_LENGTH 512
#define TAB_HEIGHT 35
#define CHAR_WIDTH 9
#define CHAR_HEIGHT 16
#define MAX_CMD_ARGS 64
#define MAX_PIPES 10


#define MAX_WATCH_COMMANDS 10
#define WATCH_INTERVAL 2  
#define HISTORY_FILE ".prakhar_history"
#define HISTORY_SIZE 10000
#define HISTORY_DISPLAY 1000


char history[HISTORY_SIZE][LINE_LENGTH];
int history_count = 0;
int history_index = 0;
int search_mode = 0;  // For Ctrl+R search
char search_term[LINE_LENGTH];
int search_term_pos = 0;

// Global variables for autocomplete selection mode
int autocomplete_mode = 0;
char autocomplete_matches[100][256];
int autocomplete_match_count = 0;
char autocomplete_prefix[256];


struct timeval last_cmd_time;
int show_timing = 1;  // Enable by default


time_t last_watch_update = 0;  // Track last update time

pid_t foreground_pid = -1;  // Track foreground process
pid_t background_pids[MAX_TABS];  // Track background processes
int background_count = 0;


typedef struct {
    pid_t pid;
    char command[LINE_LENGTH];
    char temp_file[LINE_LENGTH];
    int fd;
    int active;
} WatchProcess;


WatchProcess watch_processes[MAX_WATCH_COMMANDS];
int watch_count = 0;
int multiwatch_active = 0;



typedef struct {
    int pty_master;
    pid_t shell_pid;
    char lines[MAX_LINES][LINE_LENGTH];
    int line_count;
    int current_line;
    int is_active;
    char tab_name[32];
    int first_output;
    int scroll_offset;  // Track scroll position
    int cursor_col;     // Track cursor column position
    int prompt_length;  // Track prompt length to protect it
} Tab;


Tab tabs[MAX_TABS];
int current_tab = 0;
int tab_count = 1;
Display *display;
Window window;
GC gc;
XFontStruct *font;
int screen;
unsigned long green_color_pixel;
char command_buffer[LINE_LENGTH];
int cmd_buf_pos = 0;


int init_tab(Tab *tab, int tab_index) {
    struct winsize ws = {24, 80, 0, 0};
    
    // Create pseudoterminal
    pid_t pid = forkpty(&tab->pty_master, NULL, NULL, &ws);
    
    if (pid < 0) {
        perror("forkpty failed");
        return -1;
    }
    
    if (pid == 0) {
        // Child process
        setenv("TERM", "dumb", 1);  // Use dumb terminal
        setenv("PS1", "prakhar-terminal:$ ", 1);
        
        char *args[] = {"/bin/bash", "--norc", "--noprofile", NULL};
        execvp("/bin/bash", args);
        perror("execvp failed");
        exit(1);
    }
    
    // Parent process - rest remains same
    tab->shell_pid = pid;
    tab->line_count = 1;
    tab->current_line = 0;
    tab->is_active = 1;
    tab->first_output = 1;
    tab->scroll_offset = 0;
    tab->prompt_length = 19;
    tab->cursor_col = tab->prompt_length;
    snprintf(tab->tab_name, sizeof(tab->tab_name), "Tab %d", tab_index + 1);
    memset(tab->lines, 0, sizeof(tab->lines));
    
    // splash screen 
    const char *splash[] = {
        "",
        "  *** PRAKHAR's ADVANCED TERMINAL v2.0 ***",
        "      Custom Shell Implementation",
        "",
        "  Features:",
        "    * Multiple Tabs Support",
        "    * Command History (10,000 commands)",
        "    * File Autocomplete",
        "    * Pipes and Redirection",
        "    * Real-time MultiWatch",
        "",
        "  Type 'help' for quick reference",
        "",
        "prakhar-terminal:$ "
    };

    for (int i = 0; i < 14; i++) {
        strcpy(tab->lines[i], splash[i]);
    }
    tab->line_count = 14;
    tab->current_line = 13;


    
    // Set non-blocking I/O
    int flags = fcntl(tab->pty_master, F_GETFL, 0);
    fcntl(tab->pty_master, F_SETFL, flags | O_NONBLOCK);
    
    // Give shell time to initialize
    usleep(200000);
    
    // Clear startup output
    char discard[4096];
    while (read(tab->pty_master, discard, sizeof(discard)) > 0);
    
    return 0;
}


void process_shell_output(Tab *tab) {
    char buffer[4096];
    ssize_t bytes_read = read(tab->pty_master, buffer, sizeof(buffer) - 1);
    
    if (bytes_read <= 0) {
        if (bytes_read == 0 || (errno != EAGAIN && errno != EWOULDBLOCK)) {
            tab->is_active = 0;
        }
        return;
    }
    
    buffer[bytes_read] = '\0';
    
    // Reset scroll when new output arrives
    tab->scroll_offset = 0;
    
    for (ssize_t i = 0; i < bytes_read; i++) {
        char ch = buffer[i];
        
        // Handle ANSI escape sequences
        if (ch == 27 && i + 1 < bytes_read && buffer[i + 1] == '[') {
            i += 2;
            
            // Parse any numbers in the escape sequence
            int param = 0;
            while (i < bytes_read && buffer[i] >= '0' && buffer[i] <= '9') {
                param = param * 10 + (buffer[i] - '0');
                i++;
            }
            
            if (i >= bytes_read) break;
            
            char cmd = buffer[i];
            
            // Handle different escape sequence commands
            switch (cmd) {
                case 'J':  // Clear screen
                    if (param == 2) {
                        memset(tab->lines, 0, sizeof(tab->lines));
                        tab->line_count = 1;
                        tab->current_line = 0;
                        tab->cursor_col = 0;
                    }
                    break;
                    
                case 'H':  // Home
                    tab->current_line = 0;
                    tab->cursor_col = 0;
                    break;
                    
                case 'K':  // Erase in line
                    if (param == 0 || i == bytes_read) {
                        // Erase from cursor to end of line
                        if (tab->cursor_col < LINE_LENGTH) {
                            tab->lines[tab->current_line][tab->cursor_col] = '\0';
                        }
                    } else if (param == 2) {
                        // Erase entire line
                        memset(tab->lines[tab->current_line], 0, LINE_LENGTH);
                        tab->cursor_col = 0;
                    }
                    break;
                    
                case 'C':  // Cursor forward (right)
                    if (param == 0) param = 1;
                    tab->cursor_col += param;
                    if (tab->cursor_col >= LINE_LENGTH) {
                        tab->cursor_col = LINE_LENGTH - 1;
                    }
                    break;
                    
                case 'D':  // Cursor backward (left)
                    if (param == 0) param = 1;
                    tab->cursor_col -= param;
                    if (tab->cursor_col < 0) {
                        tab->cursor_col = 0;
                    }
                    break;
                    
                case 'A':  // Cursor up
                case 'B':  // Cursor down
                case 'G':  // Cursor horizontal absolute
                    // Ignore for now
                    break;
                    
                default:
                    // Unknown escape sequence
                    break;
            }
            continue;
        }
        // Handle newline
        else if (ch == '\n') {
            if (tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
            } else {
                memmove(tab->lines[0], tab->lines[1], 
                       (MAX_LINES - 1) * LINE_LENGTH);
                tab->current_line = MAX_LINES - 1;
            }
            memset(tab->lines[tab->current_line], 0, LINE_LENGTH);
            tab->cursor_col = 0;
        }
        // Handle carriage return
        else if (ch == '\r') {
            tab->cursor_col = 0;
        }
        // Handle backspace
        else if (ch == '\b') {
            if (tab->cursor_col > 0) {
                tab->cursor_col--;
            }
        }
        // Handle DEL (ASCII 127)
        else if (ch == 127) {
            int len = (int)strlen(tab->lines[tab->current_line]);
            if (tab->cursor_col > 0 && tab->cursor_col <= len) {
                // Delete character before cursor
                memmove(&tab->lines[tab->current_line][tab->cursor_col - 1],
                       &tab->lines[tab->current_line][tab->cursor_col],
                       len - tab->cursor_col + 1);
                tab->cursor_col--;
            }
        }
        // Handle printable characters
        else if (ch >= 32 && ch < 127) {
            int len = (int)strlen(tab->lines[tab->current_line]);
            if (tab->cursor_col < LINE_LENGTH - 1) {
                // If cursor is in middle of line, we're in overwrite mode
                // This is what bash does with readline
                if (tab->cursor_col < len) {
                    // Overwrite the character at cursor position
                    tab->lines[tab->current_line][tab->cursor_col] = ch;
                } else {
                    // Append to end
                    tab->lines[tab->current_line][tab->cursor_col] = ch;
                    tab->lines[tab->current_line][tab->cursor_col + 1] = '\0';
                }
                tab->cursor_col++;
            }
        }
        // Handle tab character
        else if (ch == '\t') {
            int spaces = 4 - (tab->cursor_col % 4);
            for (int j = 0; j < spaces && tab->cursor_col < LINE_LENGTH - 1; j++) {
                int len = (int)strlen(tab->lines[tab->current_line]);
                if (tab->cursor_col <= len) {
                    tab->lines[tab->current_line][tab->cursor_col] = ' ';
                    if (tab->cursor_col == len) {
                        tab->lines[tab->current_line][tab->cursor_col + 1] = '\0';
                    }
                }
                tab->cursor_col++;
            }
        }
    }
}

// Send input to shell
void send_to_shell(Tab *tab, const char *data, size_t len) {
    if (tab->is_active && tab->pty_master >= 0) {
        write(tab->pty_master, data, len);
    }
}

// Draw tab bar at top
void draw_tab_bar() {
    int tab_width = 120;
    
    // Draw each tab
    for (int i = 0; i < tab_count; i++) {
        int x = i * tab_width;
        
        // Set tab background color
        if (i == current_tab) {
            XSetForeground(display, gc, WhitePixel(display, screen));
        } else {
            XSetForeground(display, gc, 0x505050);  // Dark gray
        }
        XFillRectangle(display, window, gc, x, 0, tab_width - 2, TAB_HEIGHT);
        
        // Draw tab border
        XSetForeground(display, gc, BlackPixel(display, screen));
        XDrawRectangle(display, window, gc, x, 0, tab_width - 2, TAB_HEIGHT);
        
        // Draw tab text
        if (i == current_tab) {
            XSetForeground(display, gc, BlackPixel(display, screen));
        } else {
            XSetForeground(display, gc, WhitePixel(display, screen));
        }
        XDrawString(display, window, gc, x + 10, 22, 
                   tabs[i].tab_name, strlen(tabs[i].tab_name));
        
        // Draw close button (x)
        XDrawString(display, window, gc, x + tab_width - 20, 22, "x", 1);
    }
    
    // Draw "+" button for new tab
    if (tab_count < MAX_TABS) {
        int x = tab_count * tab_width;
        XSetForeground(display, gc, 0x606060);
        XFillRectangle(display, window, gc, x, 0, 35, TAB_HEIGHT);
        XSetForeground(display, gc, BlackPixel(display, screen));
        XDrawRectangle(display, window, gc, x, 0, 35, TAB_HEIGHT);
        XSetForeground(display, gc, WhitePixel(display, screen));
        XDrawString(display, window, gc, x + 12, 22, "+", 1);
    }
}

void draw_terminal_content() {
    Tab *tab = &tabs[current_tab];
    
    XSetForeground(display, gc, green_color_pixel);
    
    // Calculate visible lines
    int visible_lines = 40;
    int start_line = (tab->line_count > visible_lines) ? 
                     tab->line_count - visible_lines - tab->scroll_offset : 0;
    
    if (start_line < 0) start_line = 0;
    
    int end_line = start_line + visible_lines;
    if (end_line > tab->line_count) end_line = tab->line_count;
    
    // Draw each line
    for (int i = start_line; i < end_line; i++) {
        int y_pos = TAB_HEIGHT + 15 + (i - start_line) * CHAR_HEIGHT;
        if (strlen(tab->lines[i]) > 0) {
            XDrawString(display, window, gc, 10, y_pos, 
                       tab->lines[i], strlen(tab->lines[i]));
        }
    }
    
    // Draw cursor at correct position (only when not scrolled)
    if (tab->line_count > 0 && tab->scroll_offset == 0) {
        int cursor_line = tab->current_line - start_line;
        if (cursor_line >= 0 && cursor_line < visible_lines) {
            int y_pos = TAB_HEIGHT + 15 + cursor_line * CHAR_HEIGHT;
            int x_pos = 10;
            
            // Use cursor_col to position cursor correctly
            if (font) {
                x_pos += XTextWidth(font, tab->lines[tab->current_line], 
                                   tab->cursor_col);
            } else {
                x_pos += tab->cursor_col * CHAR_WIDTH;
            }
            
            XSetForeground(display, gc, green_color_pixel);
            XFillRectangle(display, window, gc, x_pos, y_pos - 12, 8, 15);
        }
    }
}

// Redraw entire window
void redraw_window() {
    XClearWindow(display, window);
    draw_tab_bar();
    draw_terminal_content();
    XFlush(display);
}

// Handle tab clicks
void handle_tab_click(int x, int y) {
    if (y > TAB_HEIGHT) return;
    
    int tab_width = 120;
    int clicked_tab = x / tab_width;
    
    // Check if clicked on existing tab
    if (clicked_tab < tab_count) {
        // Check if close button clicked (last 20 pixels)
        if (x % tab_width > tab_width - 20) {
            // Close tab
            if (tab_count > 1) {
                close(tabs[clicked_tab].pty_master);
                kill(tabs[clicked_tab].shell_pid, SIGTERM);
                
                // Shift tabs down
                for (int i = clicked_tab; i < tab_count - 1; i++) {
                    tabs[i] = tabs[i + 1];
                    snprintf(tabs[i].tab_name, sizeof(tabs[i].tab_name), 
                            "Tab %d", i + 1);
                }
                tab_count--;
                
                if (current_tab >= tab_count) {
                    current_tab = tab_count - 1;
                }
            }
        } else {
            // Switch to tab
            current_tab = clicked_tab;
        }
    }
    // Check if "+" button clicked
    else if (clicked_tab == tab_count && tab_count < MAX_TABS) {
        if (init_tab(&tabs[tab_count], tab_count) == 0) {
            tab_count++;
        }
    }
}

// Parse command line to detect input and output redirection
int parse_command(char *cmdline, char **args, char **input_file, char **output_file) {
    int argc = 0;
    char *token;
    char *cmd_copy = strdup(cmdline);
    *input_file = NULL;
    *output_file = NULL;
    
    token = strtok(cmd_copy, " \t\n");
    while (token != NULL && argc < MAX_CMD_ARGS - 1) {
        if (strcmp(token, "<") == 0) {
            // Next token is the input file
            token = strtok(NULL, " \t\n");
            if (token != NULL) {
                *input_file = strdup(token);
            }
        } else if (strcmp(token, ">") == 0) {
            // Next token is the output file
            token = strtok(NULL, " \t\n");
            if (token != NULL) {
                *output_file = strdup(token);
            }
        } else {
            args[argc++] = strdup(token);
        }
        token = strtok(NULL, " \t\n");
    }
    args[argc] = NULL;
    free(cmd_copy);
    return argc;
}

// Execute command with input redirection
int execute_with_redirection(char *cmdline, Tab *tab) {
    char *args[MAX_CMD_ARGS];
    char *input_file = NULL;
    char *output_file = NULL;
    
    int argc = parse_command(cmdline, args, &input_file, &output_file);
    
    // Only handle if there's redirection
    if (argc == 0 || (input_file == NULL && output_file == NULL)) {
        // Free memory
        for (int i = 0; i < argc; i++) {
            if (args[i]) free(args[i]);
        }
        return -1; // No redirection found
    }
    
    // Create pipe to capture output (only needed if output is NOT redirected to file)
    int pipefd[2];
    int use_pipe = (output_file == NULL);
    
    if (use_pipe) {
        if (pipe(pipefd) < 0) {
            perror("pipe");
            for (int i = 0; i < argc; i++) {
                if (args[i]) free(args[i]);
            }
            if (input_file) free(input_file);
            if (output_file) free(output_file);
            return -1;
        }
    }
    
    pid_t pid = fork();
    
    if (pid < 0) {
        perror("fork");
        if (use_pipe) {
            close(pipefd[0]);
            close(pipefd[1]);
        }
        for (int i = 0; i < argc; i++) {
            if (args[i]) free(args[i]);
        }
        if (input_file) free(input_file);
        if (output_file) free(output_file);
        return -1;
    }
    
    if (pid == 0) {
        // Child process
        
        // Handle INPUT redirection (<)
        if (input_file != NULL) {
            int fd_in = open(input_file, O_RDONLY);
            if (fd_in < 0) {
                char err_msg[256];
                snprintf(err_msg, sizeof(err_msg), "Error: cannot open input file %s\n", input_file);
                if (use_pipe) {
                    write(pipefd[1], err_msg, strlen(err_msg));
                    close(pipefd[1]);
                } else {
                    fprintf(stderr, "%s", err_msg);
                }
                _exit(1);
            }
            
            // Redirect stdin from file
            if (dup2(fd_in, STDIN_FILENO) < 0) {
                perror("dup2 stdin");
                close(fd_in);
                _exit(1);
            }
            close(fd_in);
        }
        
        // Handle OUTPUT redirection (>)
        if (output_file != NULL) {
            // Redirect stdout to file
            int fd_out = open(output_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
            if (fd_out < 0) {
                perror("open output file");
                _exit(1);
            }
            
            if (dup2(fd_out, STDOUT_FILENO) < 0) {
                perror("dup2 stdout");
                close(fd_out);
                _exit(1);
            }
            
            // Also redirect stderr to the same file
            if (dup2(fd_out, STDERR_FILENO) < 0) {
                perror("dup2 stderr");
                close(fd_out);
                _exit(1);
            }
            close(fd_out);
        } else {
            // No output file, redirect to pipe
            close(pipefd[0]); // Close read end
            dup2(pipefd[1], STDOUT_FILENO);
            dup2(pipefd[1], STDERR_FILENO);
            close(pipefd[1]);
        }
        
        // Execute command
        execvp(args[0], args);
        perror("execvp");
        _exit(1);
        
    } else {
        // Parent process
        
        if (use_pipe) {
            // Output not redirected to file - read from pipe and display
            close(pipefd[1]); // Close write end
            
            // Read output from child
            char output[4096];
            ssize_t bytes;
            
            while ((bytes = read(pipefd[0], output, sizeof(output) - 1)) > 0) {
                output[bytes] = '\0';
                
                // Add output to terminal display
                for (ssize_t i = 0; i < bytes; i++) {
                    char ch = output[i];
                    
                    if (ch == '\n') {
                        if (tab->line_count < MAX_LINES - 1) {
                            tab->line_count++;
                            tab->current_line = tab->line_count - 1;
                        } else {
                            memmove(tab->lines[0], tab->lines[1], 
                                   (MAX_LINES - 1) * LINE_LENGTH);
                            tab->current_line = MAX_LINES - 1;
                        }
                        memset(tab->lines[tab->current_line], 0, LINE_LENGTH);
                    } else if (ch >= 32 && ch < 127) {
                        int len = strlen(tab->lines[tab->current_line]);
                        if (len < LINE_LENGTH - 1) {
                            tab->lines[tab->current_line][len] = ch;
                            tab->lines[tab->current_line][len + 1] = '\0';
                        }
                    }
                }
            }
            
            close(pipefd[0]);
        } else {
            // Output redirected to file - just show confirmation message
            if (tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
            }
            char msg[256];
            snprintf(msg, sizeof(msg), "[Output written to %s]", output_file);
            strcpy(tab->lines[tab->current_line], msg);
        }
        
        // Wait for child to finish
        int status;
        waitpid(pid, &status, 0);
        
        // Add new prompt line
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
        tab->cursor_col = tab->prompt_length;
    }
    
    // Free memory
    for (int i = 0; i < argc; i++) {
        if (args[i]) free(args[i]);
    }
    if (input_file) free(input_file);
    if (output_file) free(output_file);
    
    return 0;
}

// Split command by pipes
int split_by_pipes(char *cmdline, char **commands) {
    int count = 0;
    char *cmd_copy = strdup(cmdline);
    char *token = strtok(cmd_copy, "|");
    
    while (token != NULL && count < MAX_PIPES) {
        // Trim leading/trailing spaces
        while (*token == ' ' || *token == '\t') token++;
        commands[count++] = strdup(token);
        token = strtok(NULL, "|");
    }
    
    free(cmd_copy);
    return count;
}

// Execute command pipeline
int execute_pipeline(char *cmdline, Tab *tab) {
    char *commands[MAX_PIPES];
    char *args[MAX_CMD_ARGS];
    char *input_file = NULL;
    char *output_file = NULL;
    
    // Split by pipes
    int num_commands = split_by_pipes(cmdline, commands);
    
    if (num_commands == 0) {
        return -1;
    }
    
    // Check if first/last command has redirection
    int first_argc = parse_command(commands[0], args, &input_file, &output_file);
    
    // Free parsed args - we'll reparse later
    for (int i = 0; i < first_argc; i++) {
        if (args[i]) free(args[i]);
    }
    if (output_file && num_commands > 1) {
        // Output redirection not allowed on first command in pipeline
        free(output_file);
        output_file = NULL;
    }
    
    // Parse last command for output redirection
    char *last_output_file = NULL;
    if (num_commands > 1) {
        char *dummy_input = NULL;
        int last_argc = parse_command(commands[num_commands - 1], args, &dummy_input, &last_output_file);
        for (int i = 0; i < last_argc; i++) {
            if (args[i]) free(args[i]);
        }
        if (dummy_input) free(dummy_input);
    }
    
    // Create pipes array
    int pipes[MAX_PIPES][2];
    pid_t pids[MAX_PIPES];
    
    // Create all needed pipes
    for (int i = 0; i < num_commands - 1; i++) {
        if (pipe(pipes[i]) < 0) {
            perror("pipe");
            for (int j = 0; j < num_commands; j++) {
                if (commands[j]) free(commands[j]);
            }
            if (input_file) free(input_file);
            if (last_output_file) free(last_output_file);
            return -1;
        }
    }
    
    // Create pipe for capturing final output (if not redirected to file)
    int output_pipe[2];
    int use_output_pipe = (last_output_file == NULL);
    
    if (use_output_pipe) {
        if (pipe(output_pipe) < 0) {
            perror("output pipe");
            for (int i = 0; i < num_commands - 1; i++) {
                close(pipes[i][0]);
                close(pipes[i][1]);
            }
            for (int j = 0; j < num_commands; j++) {
                if (commands[j]) free(commands[j]);
            }
            if (input_file) free(input_file);
            return -1;
        }
    }
    
    // Fork and execute each command
    for (int i = 0; i < num_commands; i++) {
        // Parse current command
        char *current_input = NULL;
        char *current_output = NULL;
        int argc = parse_command(commands[i], args, &current_input, &current_output);
        
        if (argc == 0) {
            // Clean up and skip
            if (current_input) free(current_input);
            if (current_output) free(current_output);
            continue;
        }
        
        pids[i] = fork();
        
        if (pids[i] < 0) {
            perror("fork");
            for (int j = 0; j < argc; j++) {
                if (args[j]) free(args[j]);
            }
            if (current_input) free(current_input);
            if (current_output) free(current_output);
            continue;
        }
        
        if (pids[i] == 0) {
            // Child process
            
            // Handle input redirection for first command
            if (i == 0 && (input_file != NULL || current_input != NULL)) {
                char *in_file = input_file ? input_file : current_input;
                int fd_in = open(in_file, O_RDONLY);
                if (fd_in < 0) {
                    perror("open input file");
                    _exit(1);
                }
                dup2(fd_in, STDIN_FILENO);
                close(fd_in);
            }
            // Redirect stdin from previous pipe
            else if (i > 0) {
                dup2(pipes[i-1][0], STDIN_FILENO);
            }
            
            // Handle output redirection for last command
            if (i == num_commands - 1) {
                if (last_output_file != NULL || current_output != NULL) {
                    char *out_file = last_output_file ? last_output_file : current_output;
                    int fd_out = open(out_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
                    if (fd_out < 0) {
                        perror("open output file");
                        _exit(1);
                    }
                    dup2(fd_out, STDOUT_FILENO);
                    dup2(fd_out, STDERR_FILENO);
                    close(fd_out);
                } else if (use_output_pipe) {
                    // Redirect to output pipe for terminal display
                    dup2(output_pipe[1], STDOUT_FILENO);
                    dup2(output_pipe[1], STDERR_FILENO);
                }
            }
            // Redirect stdout to next pipe
            else if (i < num_commands - 1) {
                dup2(pipes[i][1], STDOUT_FILENO);
            }
            
            // Close all pipe file descriptors in child
            for (int j = 0; j < num_commands - 1; j++) {
                close(pipes[j][0]);
                close(pipes[j][1]);
            }
            if (use_output_pipe) {
                close(output_pipe[0]);
                close(output_pipe[1]);
            }
            
            // Execute command
            execvp(args[0], args);
            perror("execvp");
            _exit(1);
        }
        
        // Parent process - clean up args
        for (int j = 0; j < argc; j++) {
            if (args[j]) free(args[j]);
        }
        if (current_input) free(current_input);
        if (current_output) free(current_output);
    }
    
    // Parent closes all pipes
    for (int i = 0; i < num_commands - 1; i++) {
        close(pipes[i][0]);
        close(pipes[i][1]);
    }
    
    if (use_output_pipe) {
        close(output_pipe[1]); // Close write end
        
        // Read output and display in terminal
        char output[4096];
        ssize_t bytes;
        
        while ((bytes = read(output_pipe[0], output, sizeof(output) - 1)) > 0) {
            output[bytes] = '\0';
            
            for (ssize_t i = 0; i < bytes; i++) {
                char ch = output[i];
                
                if (ch == '\n') {
                    if (tab->line_count < MAX_LINES - 1) {
                        tab->line_count++;
                        tab->current_line = tab->line_count - 1;
                    } else {
                        memmove(tab->lines[0], tab->lines[1], 
                               (MAX_LINES - 1) * LINE_LENGTH);
                        tab->current_line = MAX_LINES - 1;
                    }
                    memset(tab->lines[tab->current_line], 0, LINE_LENGTH);
                } else if (ch >= 32 && ch < 127) {
                    int len = strlen(tab->lines[tab->current_line]);
                    if (len < LINE_LENGTH - 1) {
                        tab->lines[tab->current_line][len] = ch;
                        tab->lines[tab->current_line][len + 1] = '\0';
                    }
                }
            }
        }
        
        close(output_pipe[0]);
    } else {
        // Output redirected to file
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        char msg[256];
        snprintf(msg, sizeof(msg), "[Output written to %s]", last_output_file);
        strcpy(tab->lines[tab->current_line], msg);
    }
    
    // Wait for all children
    for (int i = 0; i < num_commands; i++) {
        int status;
        waitpid(pids[i], &status, 0);
    }
    
    // Add new prompt
    if (tab->line_count < MAX_LINES - 1) {
        tab->line_count++;
        tab->current_line = tab->line_count - 1;
    }
    strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
    tab->cursor_col = tab->prompt_length;
    
    // Clean up
    for (int i = 0; i < num_commands; i++) {
        if (commands[i]) free(commands[i]);
    }
    if (input_file) free(input_file);
    if (last_output_file) free(last_output_file);
    
    return 0;
}

// Parse multiWatch command with validation
int parse_multiwatch(char *cmdline, char commands[][LINE_LENGTH]) {
    int count = 0;
    char *start = strchr(cmdline, '[');
    char *end = strrchr(cmdline, ']');  // Use strrchr to find last ]
    
    // Check for proper format
    if (!start || !end || end <= start) {
        return -1;
    }
    
    start++; // Move past '['
    
    // Calculate length and create copy
    size_t len = end - start;
    if (len == 0 || len >= LINE_LENGTH) {
        return -1;
    }
    
    char cmd_copy[LINE_LENGTH];
    strncpy(cmd_copy, start, len);
    cmd_copy[len] = '\0';
    
    // Parse commands separated by commas
    char *saveptr = NULL;
    char *token = strtok_r(cmd_copy, ",", &saveptr);
    
    while (token != NULL && count < MAX_WATCH_COMMANDS) {
        // Trim leading whitespace
        while (*token == ' ' || *token == '\t') token++;
        
        // Check if starts with quote
        if (*token != '"') {
            return -1;  // Must start with quote
        }
        token++;  // Skip opening quote
        
        // Find closing quote
        char *quote_end = strchr(token, '"');
        if (!quote_end) {
            return -1;  // No closing quote found
        }
        
        // Extract command between quotes
        *quote_end = '\0';
        
        // Validate command is not empty
        if (strlen(token) == 0) {
            return -1;
        }
        
        // Validate command doesn't contain invalid characters
        for (char *c = token; *c != '\0'; c++) {
            if (*c < 32 && *c != '\t') {  // Control characters except tab
                return -1;
            }
        }
        
        strncpy(commands[count], token, LINE_LENGTH - 1);
        commands[count][LINE_LENGTH - 1] = '\0';
        count++;
        
        token = strtok_r(NULL, ",", &saveptr);
    }
    
    // Must have at least one command
    if (count == 0) {
        return -1;
    }
    
    return count;
}

// In execute_watch_command
void execute_watch_command(const char *command, const char *temp_file) {
    char cmd_with_redirect[LINE_LENGTH * 3];
    
    while (1) {
        // Use bash -c with proper quoting
        snprintf(cmd_with_redirect, sizeof(cmd_with_redirect), 
                "/bin/bash -c '%s' > %s 2>&1", command, temp_file);
        
        system(cmd_with_redirect);
        sleep(WATCH_INTERVAL);
    }
}


// Start multiWatch processes
int start_multiwatch(char commands[][LINE_LENGTH], int cmd_count, Tab *tab) {
    watch_count = 0;
    last_watch_update = time(NULL);  // Initialize timer
    
    for (int i = 0; i < cmd_count; i++) {
        pid_t pid = fork();
        
        if (pid < 0) {
            perror("fork failed");
            continue;
        }
        
        if (pid == 0) {
            // Child process - execute command repeatedly
            char temp_file[LINE_LENGTH];
            snprintf(temp_file, sizeof(temp_file), ".temp.%d.txt", getpid());
            
            execute_watch_command(commands[i], temp_file);
            exit(0);
        } else {
            // Parent process - store watch process info
            watch_processes[watch_count].pid = pid;
            strncpy(watch_processes[watch_count].command, commands[i], LINE_LENGTH - 1);
            snprintf(watch_processes[watch_count].temp_file, LINE_LENGTH, 
                    ".temp.%d.txt", pid);
            watch_processes[watch_count].active = 1;
            
            // Open temp file for reading (will be created by child)
            usleep(100000); // Wait 100ms for file creation
            watch_processes[watch_count].fd = open(watch_processes[watch_count].temp_file, 
                                                   O_RDONLY | O_NONBLOCK);
            
            watch_count++;
        }
    }
    
    multiwatch_active = 1;
    
    // Display initial message
    if (tab->line_count < MAX_LINES - 1) {
        tab->line_count++;
        tab->current_line = tab->line_count - 1;
    }
    strcpy(tab->lines[tab->current_line], 
           "multiWatch started (updates every 2 sec). Press Ctrl+C to stop.");
    
    return watch_count;
}

// Read and display output from watch processes (every 2 seconds)
void process_multiwatch_output(Tab *tab) {
    if (!multiwatch_active) return;
    
    // Check if 2 seconds have passed since last update
    time_t current_time = time(NULL);
    if (current_time - last_watch_update < WATCH_INTERVAL) {
        return;  // Not time to update yet
    }
    
    last_watch_update = current_time;
    
    fd_set readfds;
    struct timeval timeout = {0, 100000}; // 100ms timeout
    int max_fd = -1;
    
    FD_ZERO(&readfds);
    
    // Add all watch process file descriptors
    for (int i = 0; i < watch_count; i++) {
        if (watch_processes[i].active && watch_processes[i].fd >= 0) {
            FD_SET(watch_processes[i].fd, &readfds);
            if (watch_processes[i].fd > max_fd) {
                max_fd = watch_processes[i].fd;
            }
        }
    }
    
    if (max_fd < 0) return;
    
    int result = select(max_fd + 1, &readfds, NULL, NULL, &timeout);
    
    if (result > 0) {
        for (int i = 0; i < watch_count; i++) {
            if (watch_processes[i].active && watch_processes[i].fd >= 0 &&
                FD_ISSET(watch_processes[i].fd, &readfds)) {
                
                // Read output from temp file
                char buffer[4096];
                lseek(watch_processes[i].fd, 0, SEEK_SET); // Reset to beginning
                ssize_t bytes = read(watch_processes[i].fd, buffer, sizeof(buffer) - 1);
                
                if (bytes > 0) {
                    buffer[bytes] = '\0';
                    
                    // Add separator line with command name and timestamp
                    if (tab->line_count < MAX_LINES - 1) {
                        tab->line_count++;
                        tab->current_line = tab->line_count - 1;
                    }
                    
                    // Ensure command name doesn't overflow
                    char safe_command[200];
                    strncpy(safe_command, watch_processes[i].command, sizeof(safe_command) - 1);
                    safe_command[sizeof(safe_command) - 1] = '\0';
                    
                    // Format with timestamp
                    int written = snprintf(tab->lines[tab->current_line], LINE_LENGTH,
                                          "\"%s\", current_time: %ld", safe_command, current_time);
                    
                    // Ensure null termination
                    if (written >= LINE_LENGTH) {
                        tab->lines[tab->current_line][LINE_LENGTH - 1] = '\0';
                    }
                    
                    // Add separator
                    if (tab->line_count < MAX_LINES - 1) {
                        tab->line_count++;
                        tab->current_line = tab->line_count - 1;
                    }
                    strcpy(tab->lines[tab->current_line], 
                          "----------------------------------------------------");
                    
                    // Add output lines
                    char buffer_copy[4096];
                    strncpy(buffer_copy, buffer, sizeof(buffer_copy) - 1);
                    buffer_copy[sizeof(buffer_copy) - 1] = '\0';
                    
                    char *line = strtok(buffer_copy, "\n");
                    while (line != NULL) {
                        if (tab->line_count < MAX_LINES - 1) {
                            tab->line_count++;
                            tab->current_line = tab->line_count - 1;
                        } else {
                            memmove(tab->lines[0], tab->lines[1], 
                                   (MAX_LINES - 1) * LINE_LENGTH);
                            tab->current_line = MAX_LINES - 1;
                        }
                        strncpy(tab->lines[tab->current_line], line, LINE_LENGTH - 1);
                        tab->lines[tab->current_line][LINE_LENGTH - 1] = '\0';
                        line = strtok(NULL, "\n");
                    }
                    
                    // Add closing separator
                    if (tab->line_count < MAX_LINES - 1) {
                        tab->line_count++;
                        tab->current_line = tab->line_count - 1;
                    }
                    strcpy(tab->lines[tab->current_line], 
                          "----------------------------------------------------");
                }
            }
        }
    }
}

// Stop multiWatch and cleanup
void stop_multiwatch(Tab *tab) {
    if (!multiwatch_active) return;
    
    // Kill all watch processes
    for (int i = 0; i < watch_count; i++) {
        if (watch_processes[i].active) {
            kill(watch_processes[i].pid, SIGTERM);
            waitpid(watch_processes[i].pid, NULL, 0);
            
            // Close file descriptor
            if (watch_processes[i].fd >= 0) {
                close(watch_processes[i].fd);
            }
            
            // Delete temp file
            unlink(watch_processes[i].temp_file);
            
            watch_processes[i].active = 0;
        }
    }
    
    multiwatch_active = 0;
    watch_count = 0;
    
    // Display stop message
    if (tab->line_count < MAX_LINES - 1) {
        tab->line_count++;
        tab->current_line = tab->line_count - 1;
    }
    strcpy(tab->lines[tab->current_line], "multiWatch stopped.");
    
    // Add new prompt
    if (tab->line_count < MAX_LINES - 1) {
        tab->line_count++;
        tab->current_line = tab->line_count - 1;
    }
    strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
    tab->cursor_col = tab->prompt_length;
}

// Load history from file
void load_history() {
    FILE *fp = fopen(HISTORY_FILE, "r");
    if (!fp) return;
    
    history_count = 0;
    char line[LINE_LENGTH];
    
    while (fgets(line, sizeof(line), fp) && history_count < HISTORY_SIZE) {
        // Remove newline
        line[strcspn(line, "\n")] = 0;
        if (strlen(line) > 0) {
            strncpy(history[history_count], line, LINE_LENGTH - 1);
            history[history_count][LINE_LENGTH - 1] = '\0';
            history_count++;
        }
    }
    
    fclose(fp);
    history_index = history_count;
}

// Save history to file
void save_history() {
    FILE *fp = fopen(HISTORY_FILE, "w");
    if (!fp) return;
    
    // Save last HISTORY_SIZE commands
    int start = (history_count > HISTORY_SIZE) ? history_count - HISTORY_SIZE : 0;
    for (int i = start; i < history_count; i++) {
        fprintf(fp, "%s\n", history[i % HISTORY_SIZE]);
    }
    
    fclose(fp);
}

// Add command to history
void add_to_history(const char *cmd) {
    if (strlen(cmd) == 0) return;
    
    // Don't add duplicate of last command
    if (history_count > 0 && 
        strcmp(history[(history_count - 1) % HISTORY_SIZE], cmd) == 0) {
        return;
    }
    
    strncpy(history[history_count % HISTORY_SIZE], cmd, LINE_LENGTH - 1);
    history[history_count % HISTORY_SIZE][LINE_LENGTH - 1] = '\0';
    history_count++;
    history_index = history_count;
    
    // Save to file periodically
    // save_history();
    if (history_count % 10 == 0) {
        save_history();
    }
}

// Display history command
void display_history(Tab *tab) {
    int start = (history_count > HISTORY_DISPLAY) ? 
                 history_count - HISTORY_DISPLAY : 0;
    
    for (int i = start; i < history_count; i++) {
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        } else {
            memmove(tab->lines[0], tab->lines[1], 
                   (MAX_LINES - 1) * LINE_LENGTH);
            tab->current_line = MAX_LINES - 1;
        }
        
        snprintf(tab->lines[tab->current_line], LINE_LENGTH, 
                "%d  %s", i + 1, history[i % HISTORY_SIZE]);
    }
}

// Longest common substring length
int longest_common_substring(const char *str1, const char *str2) {
    int len1 = strlen(str1);
    int len2 = strlen(str2);
    int max_len = 0;
    
    if (len1 == 0 || len2 == 0) return 0;
    
    // Dynamic programming approach
    int **dp = (int **)malloc((len1 + 1) * sizeof(int *));
    for (int i = 0; i <= len1; i++) {
        dp[i] = (int *)calloc(len2 + 1, sizeof(int));
    }
    
    for (int i = 1; i <= len1; i++) {
        for (int j = 1; j <= len2; j++) {
            if (str1[i-1] == str2[j-1]) {
                dp[i][j] = dp[i-1][j-1] + 1;
                if (dp[i][j] > max_len) {
                    max_len = dp[i][j];
                }
            }
        }
    }
    
    for (int i = 0; i <= len1; i++) {
        free(dp[i]);
    }
    free(dp);
    
    return max_len;
}

// Search history (Ctrl+R functionality)
void search_history(const char *search_str, Tab *tab) {
    int found = 0;
    int max_match_len = 0;
    char best_matches[10][LINE_LENGTH];
    int match_count = 0;
    
    // Search from most recent to oldest
    for (int i = history_count - 1; i >= 0 && i >= history_count - HISTORY_SIZE; i--) {
        const char *cmd = history[i % HISTORY_SIZE];
        
        // Exact match
        if (strstr(cmd, search_str) != NULL) {
            if (tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
            }
            snprintf(tab->lines[tab->current_line], LINE_LENGTH, 
                    "Found: %s", cmd);
            found = 1;
            break;
        }
        
        // Track best substring matches
        int match_len = longest_common_substring(search_str, cmd);
        if (match_len > max_match_len && match_len > 2) {
            max_match_len = match_len;
            match_count = 0;
            strncpy(best_matches[match_count++], cmd, LINE_LENGTH - 1);
        } else if (match_len == max_match_len && match_len > 2 && match_count < 10) {
            // Check for duplicate
            int is_dup = 0;
            for (int j = 0; j < match_count; j++) {
                if (strcmp(best_matches[j], cmd) == 0) {
                    is_dup = 1;
                    break;
                }
            }
            if (!is_dup) {
                strncpy(best_matches[match_count++], cmd, LINE_LENGTH - 1);
            }
        }
    }
    
    if (!found) {
        if (max_match_len > 2 && match_count > 0) {
            if (tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
            }
            snprintf(tab->lines[tab->current_line], LINE_LENGTH,
                    "Partial matches (length %d):", max_match_len);
            
            for (int i = 0; i < match_count; i++) {
                if (tab->line_count < MAX_LINES - 1) {
                    tab->line_count++;
                    tab->current_line = tab->line_count - 1;
                }
                snprintf(tab->lines[tab->current_line], LINE_LENGTH,
                        "  %s", best_matches[i]);
            }
        } else {
            if (tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
            }
            strcpy(tab->lines[tab->current_line], 
                  "No match for search term in history");
        }
    }
}



// Helper function: Find longest common prefix of all matches
void prakhar_find_longest_common_prefix(char matches[][256], int count, char *result) {
    if (count == 0) {
        result[0] = '\0';
        return;
    }
    
    if (count == 1) {
        strcpy(result, matches[0]);
        return;
    }
    
    // Find longest common prefix
    int pos = 0;
    int all_match = 1;
    
    while (all_match) {
        char ch = matches[0][pos];
        if (ch == '\0') break;
        
        for (int i = 1; i < count; i++) {
            if (matches[i][pos] != ch || matches[i][pos] == '\0') {
                all_match = 0;
                break;
            }
        }
        
        if (all_match) {
            result[pos] = ch;
            pos++;
        }
    }
    result[pos] = '\0';
}

// Autocomplete for files with all required features
void autocomplete_files(const char *prefix, Tab *tab) {
    DIR *dir = opendir(".");
    if (!dir) return;
    
    struct dirent *entry;
    char matches[100][256];
    int match_count = 0;
    
    // Collect all matching files
    while ((entry = readdir(dir)) != NULL && match_count < 100) {
        if (entry->d_name[0] == '.') continue;  // Skip hidden files
        if (strncmp(entry->d_name, prefix, strlen(prefix)) == 0) {
            strcpy(matches[match_count], entry->d_name);
            match_count++;
        }
    }
    closedir(dir);
    
    // Case 1: No matches - do nothing (as per requirement iii)
    if (match_count == 0) {
        return;
    }
    
    // Case 2: Single match - auto complete fully (as per requirement i)
    if (match_count == 1) {
        int prefix_len = strlen(prefix);
        
        // Update command buffer - remove prefix and add full match
        cmd_buf_pos -= prefix_len;
        command_buffer[cmd_buf_pos] = '\0';
        
        if (cmd_buf_pos + strlen(matches[0]) < LINE_LENGTH - 1) {
            strcat(command_buffer, matches[0]);
            cmd_buf_pos += strlen(matches[0]);
            
            // Clear the partial text from shell buffer
            for (int i = 0; i < prefix_len; i++) {
                send_to_shell(tab, "\b \b", 3);  // Backspace-space-backspace
            }
            
            // Send complete filename to shell
            for (size_t i = 0; i < strlen(matches[0]); i++) {
                send_to_shell(tab, &matches[0][i], 1);
            }
        }
        return;
    }
    
    // Case 3: Multiple matches (as per requirement ii)
    // Step 1: Find longest common substring
    char common_prefix[256];
    prakhar_find_longest_common_prefix(matches, match_count, common_prefix);
    
    int prefix_len = strlen(prefix);
    int common_len = strlen(common_prefix);
    
    // If common prefix is longer than what user typed, complete up to that
    if (common_len > prefix_len) {
        char additional[256];
        strcpy(additional, common_prefix + prefix_len);
        
        // Update command buffer
        if (cmd_buf_pos + strlen(additional) < LINE_LENGTH - 1) {
            strcat(command_buffer, additional);
            cmd_buf_pos += strlen(additional);
            
            // Send additional characters to shell
            for (size_t i = 0; i < strlen(additional); i++) {
                send_to_shell(tab, &additional[i], 1);
            }
        }
    }
    
    // Check if still multiple files after common prefix completion
    int still_multiple = 0;
    for (int i = 1; i < match_count; i++) {
        if (strcmp(matches[0], matches[i]) != 0) {
            still_multiple = 1;
            break;
        }
    }
    
    // If still multiple files, show list and ask user to choose
    // If still multiple files, show list and ask user to choose
    if (still_multiple) {
        // Show list of matches
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "");
        
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "Multiple matches found. Please choose:");
        
        // Store matches for selection
        autocomplete_match_count = (match_count > 9) ? 9 : match_count;
        for (int i = 0; i < autocomplete_match_count; i++) {
            strcpy(autocomplete_matches[i], matches[i]);
            
            if (tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
            }
            snprintf(tab->lines[tab->current_line], LINE_LENGTH,
                    "  %d) %s", i + 1, matches[i]);
        }
        
        if (match_count > 9) {
            if (tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
            }
            strcpy(tab->lines[tab->current_line], "  ... and more");
        }
        
        // Empty line before instruction
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "");
        
        // Show instruction
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "Enter number (1-9) or press Esc:");
        
        // Add prompt line where user will continue typing
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ nil");
        tab->cursor_col = strlen(tab->lines[tab->current_line]);
        
        // Store the common prefix for selection handler
        strncpy(autocomplete_prefix, common_prefix, sizeof(autocomplete_prefix) - 1);
        
        // Enter autocomplete selection mode
        autocomplete_mode = 1;
    }


}



/* ============================================
 * PRAKHAR'S MODULAR KEY HANDLER FUNCTIONS
 * Breaking down into smaller components for better organization
 * ============================================ */

// Handle search mode key inputs
int prakhar_handle_search_input(Tab *tab, KeySym keysym, char *buf, int len) {
    if (keysym == XK_Return || keysym == XK_KP_Enter) {
        search_term[search_term_pos] = '\0';
        search_history(search_term, tab);
        search_mode = 0;
        search_term_pos = 0;
        
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
        tab->cursor_col = tab->prompt_length;
        return 1;
    } else if (keysym == XK_Escape) {
        search_mode = 0;
        search_term_pos = 0;
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
        tab->cursor_col = tab->prompt_length;
        return 1;
    } else if (keysym == XK_BackSpace && search_term_pos > 0) {
        search_term_pos--;
        int len = strlen(tab->lines[tab->current_line]);
        if (len > 0) {
            tab->lines[tab->current_line][len - 1] = '\0';
            tab->cursor_col--;
        }
        return 1;
    } else if (len > 0 && buf[0] >= 32 && buf[0] < 127) {
        if (search_term_pos < LINE_LENGTH - 1) {
            search_term[search_term_pos++] = buf[0];
            int line_len = strlen(tab->lines[tab->current_line]);
            if (line_len < LINE_LENGTH - 1) {
                tab->lines[tab->current_line][line_len] = buf[0];
                tab->lines[tab->current_line][line_len + 1] = '\0';
                tab->cursor_col++;
            }
        }
        return 1;
    }
    return 1;
}


// Handle autocomplete selection mode
int prakhar_handle_autocomplete_selection(Tab *tab, KeySym keysym, char *buf, int len) {
    if (keysym == XK_Return || keysym == XK_KP_Enter) {
        autocomplete_mode = 0;
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
        strcat(tab->lines[tab->current_line], command_buffer);
        tab->cursor_col = strlen(tab->lines[tab->current_line]);
        return 1;
    } 
    else if (len > 0 && buf[0] >= '1' && buf[0] <= '9') {
        int selection = buf[0] - '0';
        
        if (selection > 0 && selection <= autocomplete_match_count) {
            int partial_len = strlen(autocomplete_prefix);
            
            // STEP 1: Clear bash's buffer completely
            send_to_shell(tab, "\025", 1);  // Ctrl+U
            usleep(5000);
            char discard[4096];
            while (read(tab->pty_master, discard, sizeof(discard)) > 0);
            
            // STEP 2: Update our command buffer
            cmd_buf_pos -= partial_len;
            command_buffer[cmd_buf_pos] = '\0';
            
            int add_len = strlen(autocomplete_matches[selection - 1]);
            if (cmd_buf_pos + add_len < LINE_LENGTH - 1) {
                strcat(command_buffer, autocomplete_matches[selection - 1]);
                cmd_buf_pos += add_len;
            }
            
            autocomplete_mode = 0;
            
            // STEP 3: Update display
            if (tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
            }
            strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
            strcat(tab->lines[tab->current_line], command_buffer);
            tab->cursor_col = strlen(tab->lines[tab->current_line]);
            
            // STEP 4: Send ENTIRE command to bash
            for (size_t i = 0; i < strlen(command_buffer); i++) {
                send_to_shell(tab, &command_buffer[i], 1);
            }
            
            // STEP 5: Drain echo
            usleep(5000);
            while (read(tab->pty_master, discard, sizeof(discard)) > 0);
        }
        return 1;
    } 
    else if (keysym == XK_Escape) {
        autocomplete_mode = 0;
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
        strcat(tab->lines[tab->current_line], command_buffer);
        tab->cursor_col = strlen(tab->lines[tab->current_line]);
        return 1;
    }
    else {
        // Exit autocomplete on any other key
        autocomplete_mode = 0;
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
        strcat(tab->lines[tab->current_line], command_buffer);
        tab->cursor_col = strlen(tab->lines[tab->current_line]);
        return 0;  // Continue processing
    }
}



// Handle history navigation (Up/Down arrows)
void prakhar_navigate_history_up(Tab *tab) {
    if (history_index > 0) {
        history_index--;
        send_to_shell(tab, "\025", 1);
        usleep(10000);
        char discard[4096];
        while (read(tab->pty_master, discard, sizeof(discard)) > 0);
        
        cmd_buf_pos = 0;
        memset(command_buffer, 0, sizeof(command_buffer));
        
        const char *hist_cmd = history[history_index % HISTORY_SIZE];
        strncpy(command_buffer, hist_cmd, LINE_LENGTH - 1);
        cmd_buf_pos = strlen(command_buffer);
        
        int len = strlen(tab->lines[tab->current_line]);
        if (len > tab->prompt_length) {
            tab->lines[tab->current_line][tab->prompt_length] = '\0';
        }
        strcat(tab->lines[tab->current_line], command_buffer);
        tab->cursor_col = strlen(tab->lines[tab->current_line]);
        
        for (size_t i = 0; i < strlen(command_buffer); i++) {
            send_to_shell(tab, &command_buffer[i], 1);
        }
        
        usleep(5000);
        while (read(tab->pty_master, discard, sizeof(discard)) > 0);
    }
}

void prakhar_navigate_history_down(Tab *tab) {
    if (history_index < history_count) {
        history_index++;
        send_to_shell(tab, "\025", 1);
        usleep(10000);
        char discard[4096];
        while (read(tab->pty_master, discard, sizeof(discard)) > 0);
        
        cmd_buf_pos = 0;
        memset(command_buffer, 0, sizeof(command_buffer));
        
        if (history_index < history_count) {
            const char *hist_cmd = history[history_index % HISTORY_SIZE];
            strncpy(command_buffer, hist_cmd, LINE_LENGTH - 1);
            cmd_buf_pos = strlen(command_buffer);
            
            int len = strlen(tab->lines[tab->current_line]);
            if (len > tab->prompt_length) {
                tab->lines[tab->current_line][tab->prompt_length] = '\0';
            }
            strcat(tab->lines[tab->current_line], command_buffer);
            tab->cursor_col = strlen(tab->lines[tab->current_line]);
            
            for (size_t i = 0; i < strlen(command_buffer); i++) {
                send_to_shell(tab, &command_buffer[i], 1);
            }
            
            usleep(5000);
            while (read(tab->pty_master, discard, sizeof(discard)) > 0);
        } else {
            int len = strlen(tab->lines[tab->current_line]);
            if (len > tab->prompt_length) {
                tab->lines[tab->current_line][tab->prompt_length] = '\0';
            }
            tab->cursor_col = tab->prompt_length;
        }
    }
}

// Handle custom commands (clear, about, help, history)
int prakhar_execute_custom_command(Tab *tab, const char *cmd) {
    if (strcmp(cmd, "clear") == 0) {
        send_to_shell(tab, "\025", 1);
        usleep(10000);
        char discard[4096];
        while (read(tab->pty_master, discard, sizeof(discard)) > 0);
        
        memset(tab->lines, 0, sizeof(tab->lines));
        tab->line_count = 1;
        tab->current_line = 0;
        tab->scroll_offset = 0;
        tab->cursor_col = tab->prompt_length;
        strcpy(tab->lines[0], "prakhar-terminal:$ ");
        
        cmd_buf_pos = 0;
        memset(command_buffer, 0, sizeof(command_buffer));
        return 1;
    }
    
    if (strcmp(cmd, "history") == 0) {
        send_to_shell(tab, "\025", 1);
        usleep(10000);
        char discard[4096];
        while (read(tab->pty_master, discard, sizeof(discard)) > 0);
        
        display_history(tab);
        
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
        tab->cursor_col = tab->prompt_length;
        
        cmd_buf_pos = 0;
        memset(command_buffer, 0, sizeof(command_buffer));
        return 1;
    }
    
    if (strcmp(cmd, "about") == 0) {
        send_to_shell(tab, "\025", 1);
        usleep(10000);
        char discard[4096];
        while (read(tab->pty_master, discard, sizeof(discard)) > 0);
        
        const char *about[] = {
            "", "===============================================",
            "  PRAKHAR's CUSTOM TERMINAL", "===============================================",
            "", "  Author: Prakhar", "  Version: 2.0", "  Built: October 2025", "",
            "  Features Implemented:", "  * Multiple Tabs Support",
            "  * Command History (10,000 commands)", "  * Searchable History (Ctrl+R)",
            "  * File Autocomplete (Tab key)", "  * Input/Output Redirection",
            "  * Pipe Support (Multi-command)", "  * MultiWatch (Parallel monitoring)",
            "  * Custom Key Bindings", "  * Command Timing Display", "",
            "  Special Commands:", "    clear    - Clear screen",
            "    history  - Show command history", "    about    - Show this info",
            "    help     - Show command reference", "    Ctrl+R   - Search history",
            "    Ctrl+C   - Interrupt command", "    Ctrl+L   - Clear screen", "",
            "===============================================", ""
        };
        
        for (int i = 0; i < 29; i++) {
            if (tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
            }
            strcpy(tab->lines[tab->current_line], about[i]);
        }
        
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
        tab->cursor_col = tab->prompt_length;
        
        cmd_buf_pos = 0;
        memset(command_buffer, 0, sizeof(command_buffer));
        return 1;
    }
    
    if (strcmp(cmd, "help") == 0) {
        send_to_shell(tab, "\025", 1);
        usleep(10000);
        char discard[4096];
        while (read(tab->pty_master, discard, sizeof(discard)) > 0);
        
        const char *help[] = {
            "", "QUICK REFERENCE GUIDE", "---------------------------------------", "",
            "CUSTOM COMMANDS:", "  clear          Clear the screen",
            "  history        Show command history", "  about          Show terminal info",
            "  help           Show this help", "", "KEYBOARD SHORTCUTS:",
            "  Ctrl+R         Search command history", "  Ctrl+C         Cancel/interrupt command",
            "  Ctrl+L         Clear screen", "  Tab            Autocomplete filename",
            "  Up/Down        Navigate command history", "  PageUp/Down    Scroll terminal output",
            "", "FILE OPERATIONS:", "  command < file   Input redirection",
            "  command > file   Output redirection", "  cmd1 | cmd2      Pipe commands", "",
            "EXAMPLES:", "  cat file.txt", "  ls | grep txt", "  echo hello > output.txt",
            "  sort < input.txt > sorted.txt", "  multiWatch [\"date\", \"uptime\"]", "",
            "---------------------------------------", ""
        };
        
        for (int i = 0; i < 28; i++) {
            if (tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
            }
            strcpy(tab->lines[tab->current_line], help[i]);
        }
        
        if (tab->line_count < MAX_LINES - 1) {
            tab->line_count++;
            tab->current_line = tab->line_count - 1;
        }
        strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
        tab->cursor_col = tab->prompt_length;
        
        cmd_buf_pos = 0;
        memset(command_buffer, 0, sizeof(command_buffer));
        return 1;
    }
    
    return 0; // Not a custom command
}

// Handle Ctrl key combinations
void prakhar_handle_ctrl_commands(Tab *tab, KeySym keysym) {
    if (keysym == XK_r || keysym == XK_R) {
        if (!multiwatch_active) {
            search_mode = 1;
            search_term_pos = 0;
            memset(search_term, 0, sizeof(search_term));
            
            if (tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
            }
            strcpy(tab->lines[tab->current_line], "Enter search term: ");
            tab->cursor_col = strlen(tab->lines[tab->current_line]);
        }
    }
    else if (keysym == XK_a || keysym == XK_A) {
        if (!multiwatch_active) send_to_shell(tab, "\001", 1);
    }
    else if (keysym == XK_e || keysym == XK_E) {
        if (!multiwatch_active) send_to_shell(tab, "\005", 1);
    }
    else if (keysym == XK_c || keysym == XK_C) {
        if (multiwatch_active) {
            stop_multiwatch(tab);
        } else {
            send_to_shell(tab, "\003", 1);
            cmd_buf_pos = 0;
            memset(command_buffer, 0, sizeof(command_buffer));
        }
    }
    else if (keysym == XK_z || keysym == XK_Z) {
        if (!multiwatch_active) send_to_shell(tab, "\032", 1);
    }
    else if (keysym == XK_d || keysym == XK_D) {
        if (!multiwatch_active) send_to_shell(tab, "\004", 1);
    }
    else if (keysym == XK_l || keysym == XK_L) {
        if (!multiwatch_active) {
            memset(tab->lines, 0, sizeof(tab->lines));
            tab->line_count = 1;
            tab->current_line = 0;
            tab->scroll_offset = 0;
            tab->cursor_col = tab->prompt_length;
            strcpy(tab->lines[0], "prakhar-terminal:$ ");
            cmd_buf_pos = 0;
            memset(command_buffer, 0, sizeof(command_buffer));
        }
    }
}

// Main key press handler
void handle_key_press(XKeyEvent *event) {
    char buf[32];
    KeySym keysym;
    int len = XLookupString(event, buf, sizeof(buf) - 1, &keysym, NULL);
    
    Tab *tab = &tabs[current_tab];
    
    // Delegate to specialized handlers
    if (search_mode) {
        prakhar_handle_search_input(tab, keysym, buf, len);
        return;
    }
    
   if (autocomplete_mode) {
        if (prakhar_handle_autocomplete_selection(tab, keysym, buf, len)) {
            return;  
        }
       
    }

    
    // Handle special keys
    if (keysym == XK_Escape) {
        if (multiwatch_active) stop_multiwatch(tab);
        save_history();
        exit(0);
    }
    else if (keysym == XK_Page_Up) {
        if (tab->scroll_offset < tab->line_count - 40) {
            tab->scroll_offset += 5;
            if (tab->scroll_offset > tab->line_count - 40) {
                tab->scroll_offset = tab->line_count - 40;
            }
        }
        return;
    }
    else if (keysym == XK_Page_Down) {
        if (tab->scroll_offset > 0) {
            tab->scroll_offset -= 5;
            if (tab->scroll_offset < 0) tab->scroll_offset = 0;
        }
        return;
    }
    else if (keysym == XK_Return || keysym == XK_KP_Enter) {
        if (multiwatch_active) return;
        
        tab->scroll_offset = 0;
        command_buffer[cmd_buf_pos] = '\0';
        int send_to_shell_flag = 1;
        
        if (strlen(command_buffer) > 0) {
            add_to_history(command_buffer);
            gettimeofday(&last_cmd_time, NULL);
        }
        
        // Check custom commands first
        if (prakhar_execute_custom_command(tab, command_buffer)) {
            return;
        }
        
        // Check for multiWatch
        if (strncmp(command_buffer, "multiWatch", 10) == 0) {
            send_to_shell(tab, "\025", 1);
            usleep(10000);
            char discard[4096];
            while (read(tab->pty_master, discard, sizeof(discard)) > 0);
            
            char commands[MAX_WATCH_COMMANDS][LINE_LENGTH];
            int cmd_count = parse_multiwatch(command_buffer, commands);
            
            if (cmd_count > 0) {
                start_multiwatch(commands, cmd_count, tab);
            } else {
                if (tab->line_count < MAX_LINES - 1) {
                    tab->line_count++;
                    tab->current_line = tab->line_count - 1;
                }
                strcpy(tab->lines[tab->current_line], "Error: Invalid multiWatch syntax.");
                
                if (tab->line_count < MAX_LINES - 1) {
                    tab->line_count++;
                    tab->current_line = tab->line_count - 1;
                }
                strcpy(tab->lines[tab->current_line], "prakhar-terminal:$ ");
                tab->cursor_col = tab->prompt_length;
            }
            
            cmd_buf_pos = 0;
            memset(command_buffer, 0, sizeof(command_buffer));
            return;
        }
        
        // Handle redirection and pipes
        if (strchr(command_buffer, '|') == NULL &&
            (strchr(command_buffer, '<') != NULL || strchr(command_buffer, '>') != NULL)) {
            if (execute_with_redirection(command_buffer, tab) >= 0) {
                send_to_shell_flag = 0;
            }
        }
        
        if (send_to_shell_flag) {
            send_to_shell(tab, "\n", 1);
        }
        
        // Show timing
        if (show_timing && send_to_shell_flag && strlen(command_buffer) > 0) {
            struct timeval end_time;
            gettimeofday(&end_time, NULL);
            long ms = (end_time.tv_sec - last_cmd_time.tv_sec) * 1000 +
                      (end_time.tv_usec - last_cmd_time.tv_usec) / 1000;
            
            if (ms >= 0 && tab->line_count < MAX_LINES - 1) {
                tab->line_count++;
                tab->current_line = tab->line_count - 1;
                char timing_msg[LINE_LENGTH];
                snprintf(timing_msg, sizeof(timing_msg), "[⏱ Completed in %ld ms]", ms);
                strcpy(tab->lines[tab->current_line], timing_msg);
            }
        }
        
        tab->cursor_col = tab->prompt_length;
        cmd_buf_pos = 0;
        memset(command_buffer, 0, sizeof(command_buffer));
    }
    else if (keysym == XK_BackSpace) {
        if (!multiwatch_active) {
            if (cmd_buf_pos > 0) {
                cmd_buf_pos--;
                command_buffer[cmd_buf_pos] = '\0';
            }
            send_to_shell(tab, "\177", 1);
        }
    }
    else if (keysym == XK_Tab) {
        if (!multiwatch_active) {
            char *last_space = strrchr(command_buffer, ' ');
            char *partial = last_space ? last_space + 1 : command_buffer;
            
            if (strlen(partial) > 0) {
                autocomplete_files(partial, tab);
            } else {
                send_to_shell(tab, "\t", 1);
            }
        }
    }
    else if (keysym == XK_Up) {
        if (!multiwatch_active && !search_mode && !autocomplete_mode) {
            prakhar_navigate_history_up(tab);
        }
    }
    else if (keysym == XK_Down) {
        if (!multiwatch_active && !search_mode && !autocomplete_mode) {
            prakhar_navigate_history_down(tab);
        }
    }
    else if (keysym == XK_Left) {
        if (!multiwatch_active) send_to_shell(tab, "\033[D", 3);
    }
    else if (keysym == XK_Right) {
        if (!multiwatch_active) send_to_shell(tab, "\033[C", 3);
    }
    else if (len > 0) {
        if (event->state & ControlMask) {
            prakhar_handle_ctrl_commands(tab, keysym);
        } else {
            if (!multiwatch_active) {
                if (buf[0] >= 32 && buf[0] < 127) {
                    if (cmd_buf_pos < LINE_LENGTH - 1) {
                        command_buffer[cmd_buf_pos] = buf[0];
                        cmd_buf_pos++;
                        command_buffer[cmd_buf_pos] = '\0';
                    }
                }
                send_to_shell(tab, buf, len);
            }
        }
    }
}


// Signal handler for child processes
void sigchld_handler(int sig) {
    (void)sig;
    int status;
    pid_t pid;
    
    // Reap all terminated child processes
    while ((pid = waitpid(-1, &status, WNOHANG)) > 0) {
        // Check if it was a background process
        for (int i = 0; i < background_count; i++) {
            if (background_pids[i] == pid) {
                // Remove from background list
                for (int j = i; j < background_count - 1; j++) {
                    background_pids[j] = background_pids[j + 1];
                }
                background_count--;
                break;
            }
        }
        
        if (pid == foreground_pid) {
            foreground_pid = -1;
        }
    }
}


int main() {
    // Open X11 display
    display = XOpenDisplay(NULL);
    if (!display) {
        fprintf(stderr, "Error: Cannot open X display\n");
        return 1;
    }
    
    screen = DefaultScreen(display);
    
    // Set up signal handlers
    struct sigaction sa;
    sa.sa_handler = sigchld_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = SA_RESTART | SA_NOCLDSTOP;
    if (sigaction(SIGCHLD, &sa, NULL) == -1) {
        perror("sigaction");
        return 1;
    }
    
    // Initialize background process tracking
    memset(background_pids, 0, sizeof(background_pids));
    background_count = 0;
    foreground_pid = -1;
    
    
    
    // Allocate green color
    Colormap colormap = DefaultColormap(display, screen);
    XColor green_color, exact_color;
    if (!XAllocNamedColor(display, colormap, "#00ff00", 
                         &green_color, &exact_color)) {
        fprintf(stderr, "Warning: Cannot allocate green color\n");
        green_color_pixel = WhitePixel(display, screen);
    } else {
        green_color_pixel = green_color.pixel;
    }
    
    // Create main window
    window = XCreateSimpleWindow(display, DefaultRootWindow(display),
                                 100, 100, 1200, 720, 2,
                                 WhitePixel(display, screen),
                                 BlackPixel(display, screen));
    
    // Set window properties
    XStoreName(display, window, "Prakhar's Advanced Shell v2.0 - Custom Implementation");

    // Select input events
        XSelectInput(display, window, 
                    ExposureMask | KeyPressMask | ButtonPressMask | 
                    ButtonReleaseMask | StructureNotifyMask);

    
    // Create graphics context
    gc = XCreateGC(display, window, 0, NULL);
    
    XFontStruct *font = XLoadQueryFont(display,
        "-misc-fixed-bold-r-normal--15-120-100-100-c-90-iso8859-1");
    if (font) {
        XSetFont(display, gc, font->fid);
    } else {
        fprintf(stderr, "Could not load font, using default.\n");
    }
    
    // Map window to display
    XMapWindow(display, window);
    
    // Initialize first tab
    memset(tabs, 0, sizeof(tabs));
    if (init_tab(&tabs[0], 0) < 0) {
        fprintf(stderr, "Error: Failed to initialize terminal\n");
        return 1;
    }


    // Load command history
    load_history();
    // Main event loop
    int running = 1;
    while (running) {
        fd_set readfds;
        int max_fd = ConnectionNumber(display);
        
        FD_ZERO(&readfds);
        FD_SET(ConnectionNumber(display), &readfds);
        
        // Add PTY file descriptors
        for (int i = 0; i < tab_count; i++) {
            if (tabs[i].is_active && tabs[i].pty_master >= 0) {
                FD_SET(tabs[i].pty_master, &readfds);
                if (tabs[i].pty_master > max_fd) {
                    max_fd = tabs[i].pty_master;
                }
            }
        }
        
        // Wait for events with timeout
        struct timeval timeout = {0, 50000};  // 50ms
        int result = select(max_fd + 1, &readfds, NULL, NULL, &timeout);
        
        if (result < 0) {
            if (errno == EINTR) continue;
            perror("select");
            break;
        }
        
        int need_redraw = 0;
        
        // Check for shell output
        for (int i = 0; i < tab_count; i++) {
            if (tabs[i].is_active && tabs[i].pty_master >= 0 &&
                FD_ISSET(tabs[i].pty_master, &readfds)) {
                process_shell_output(&tabs[i]);
                need_redraw = 1;
            }
        }
        
        if (multiwatch_active) {
            process_multiwatch_output(&tabs[current_tab]);
            need_redraw = 1;
        }
        // Process X11 events
        while (XPending(display) > 0) {
            XEvent event;
            XNextEvent(display, &event);
            
            switch (event.type) {
                case Expose:
                    need_redraw = 1;
                    break;
                    
                case KeyPress:
                    handle_key_press(&event.xkey);
                    need_redraw = 1;
                    break;
                    
               case ButtonPress:
                    if (event.xbutton.button == Button4) {  // Scroll up
                        Tab *tab = &tabs[current_tab];
                        if (tab->scroll_offset < tab->line_count - 40) {
                            tab->scroll_offset += 3;
                            if (tab->scroll_offset > tab->line_count - 40) {
                                tab->scroll_offset = tab->line_count - 40;
                            }
                            need_redraw = 1;
                        }
                    } else if (event.xbutton.button == Button5) {  // Scroll down
                        Tab *tab = &tabs[current_tab];
                        if (tab->scroll_offset > 0) {
                            tab->scroll_offset -= 3;
                            if (tab->scroll_offset < 0) {
                                tab->scroll_offset = 0;
                            }
                            need_redraw = 1;
                        }
                    } else {
                        handle_tab_click(event.xbutton.x, event.xbutton.y);
                        need_redraw = 1;
                    }
                    break;
            }
        }
        
        // Redraw if needed
        if (need_redraw) {
            redraw_window();
        }
    }
    
    // Save history before exit
    save_history();

    // Cleanup
    for (int i = 0; i < tab_count; i++) {
        if (tabs[i].is_active) {
            close(tabs[i].pty_master);
            kill(tabs[i].shell_pid, SIGTERM);
            waitpid(tabs[i].shell_pid, NULL, 0);
        }
    }
    
    if (font) XFreeFont(display, font);
    XFreeGC(display, gc);
    XDestroyWindow(display, window);
    XCloseDisplay(display);
    
    return 0;
}
