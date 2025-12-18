# User-Space Process Scheduler

A user-space process scheduler in C that simulates OS-style time slicing using Round-Robin scheduling with periodic SIGALRM interrupts.

## Table of Contents

- [Features](#features)
- [Quick Start](#quick-start)
- [Building](#building)
- [Usage](#usage)
- [How It Works](#how-it-works)
- [Example Output](#example-output)
- [Edge Cases Handled](#edge-cases-handled)
- [Technical Details](#technical-details)
- [Limitations](#limitations)

## Features

- **Round-Robin Scheduling**: Fair time-sliced execution with configurable quantum (default: 100ms)
- **Signal-Based Context Switching**: Uses `setitimer()` and `SIGALRM` to trigger context switches
- **Process State Management**: Tracks READY, RUNNING, and FINISHED states
- **Command Input**: Accepts commands from command-line arguments or a file
- **Timeline Instrumentation**: Records context switch events with timestamps (enabled with DEBUG flag)
- **Robust Error Handling**: Handles edge cases like process termination, invalid commands, and cleanup
- **Zero-Overhead Debugging**: Timeline instrumentation has no performance impact when disabled

## Quick Start

1. **Build the scheduler:**
   ```bash
   make
   ```

2. **Run with multiple commands:**
   ```bash
   ./scheduler "sleep 2" "echo hello" "date"
   ```

3. **Build with timeline instrumentation:**
   ```bash
   make debug
   ./scheduler "sleep 2" "echo hello" "date"
   ```

## Building

### Using Makefile (Recommended)

Compile the scheduler using the provided Makefile:

```bash
# Standard build (no instrumentation)
make

# Debug build with timeline instrumentation
make debug

# Clean build artifacts
make clean
```

### Manual Compilation

```bash
# Standard build (no instrumentation)
gcc -Wall -Wextra -std=c11 -pedantic -o scheduler scheduler.c

# Debug build with timeline instrumentation
gcc -Wall -Wextra -std=c11 -pedantic -DDEBUG=1 -o scheduler scheduler.c
```

### Build Requirements

- GCC compiler (or compatible C compiler)
- POSIX-compliant system (Linux, macOS, BSD)
- Standard C library with POSIX extensions

## Usage

### Command-Line Arguments

Run multiple commands directly by providing them as quoted arguments:

```bash
./scheduler "sleep 5" "echo hello" "ls -l"
```

Each quoted string is treated as a separate command and will be executed as a scheduled process.

### File Input

Read commands from a file (one command per line):

```bash
./scheduler -f commands.txt
```

Example `commands.txt`:
```
sleep 10
echo "Process 1"
ls -la
cat /etc/passwd | head -5
date
```

**Note:** Empty lines in the file are ignored. Each non-empty line becomes a separate scheduled process.

### Command Format

- Commands can include arguments and options
- Shell features like pipes (`|`) and redirects (`>`, `>>`) work as expected
- Commands are executed using `execvp()`, so they must be in `PATH` or use absolute paths

## How It Works

### Architecture

1. **Process Creation**: Each command is forked into a child process that immediately stops itself with `SIGSTOP` before executing via `execvp()`.

2. **Ready Queue**: Processes are maintained in a circular linked list (ready queue) in READY state.

3. **Timer Setup**: `setitimer()` is configured to send `SIGALRM` every 100ms (the time quantum).

4. **Signal Handler**: The `SIGALRM` handler sets a flag that the main loop checks to trigger context switches.

5. **Context Switching**:
   - On `SIGALRM`: Current process receives `SIGSTOP` (moves to READY)
   - Next process in queue receives `SIGCONT` (moves to RUNNING)
   - Round-Robin: Processes are cycled through in order

6. **Process Completion**: `waitpid()` with `WNOHANG` periodically checks for finished processes, which are removed from the queue.

### Process States

- **READY**: Process is stopped and waiting to run
- **RUNNING**: Process is currently executing
- **FINISHED**: Process has terminated

### Signal Safety

- The signal handler uses a `volatile sig_atomic_t` flag to communicate with the main loop
- All signal-unsafe operations are performed in the main loop, not the handler
- Race conditions are minimized by checking the flag and processing in the main loop

## Example Output

### Standard Output

```
[SCHEDULER] Creating 3 process(es)
[SCHEDULER] Created process 12345: sleep
[SCHEDULER] Created process 12346: echo
[SCHEDULER] Created process 12347: ls
[SCHEDULER] Starting Round-Robin scheduler (quantum: 100ms)
[SCHEDULER] Process 12345 (sleep) STARTED
[SCHEDULER] Process 12345 (sleep) STOPPED
[SCHEDULER] Process 12346 (echo) STARTED
[SCHEDULER] Process 12346 (echo) STOPPED
[SCHEDULER] Process 12347 (ls) STARTED
[SCHEDULER] Process 12346 (echo) FINISHED with exit status 0
[SCHEDULER] Process 12347 (ls) STOPPED
[SCHEDULER] Process 12345 (sleep) STARTED
...
[SCHEDULER] All processes finished
```

### With Timeline Instrumentation (DEBUG build)

When compiled with `make debug`, the scheduler prints a detailed timeline at exit showing all context switches and time slices:

```
[SCHEDULER] === Scheduling Timeline ===
Time (ms)  | PID Out | PID In  | Time Slice
-----------+---------+---------+------------
       100 |   12345 |   12346 | 0-100ms (PID 12345)
       200 |   12346 |   12347 | 100-200ms (PID 12346)
       300 |   12347 |   12345 | 200-300ms (PID 12347)
       400 |   12345 |   12346 | 300-400ms (PID 12345)
       450 |   12346 |    (end) | 400-450ms (PID 12346)
[SCHEDULER] === End Timeline ===
```

**Timeline Columns:**
- **Time (ms)**: Timestamp of each context switch in milliseconds since scheduler start
- **PID Out**: Process ID that was switched out (or "(none)" if no process was running)
- **PID In**: Process ID that was switched in (or "(none)" if switching to idle)
- **Time Slice**: The time range and PID for each execution slice

**Interpreting the Timeline:**
- Each row represents a context switch event
- The "Time Slice" column shows which process ran during that time period
- The first process starts at time 0ms
- Context switches occur at regular intervals (every 100ms by default)
- The final row shows when the last process finished

## Edge Cases Handled

1. **Single Process**: Works correctly with only one process
2. **Process Exits Mid-Quantum**: Detected via `waitpid()` and removed from queue
3. **Invalid Commands**: Skipped during creation, error messages printed
4. **Cleanup**: All child processes are terminated and cleaned up on exit
5. **Empty Queue**: Gracefully handles when all processes finish

## Technical Details

### Time Quantum

The default time quantum is 100ms, defined in the `time_quantum_ms` variable. To change it:

1. Edit `scheduler.c` and modify the `time_quantum_ms` variable (line ~36)
2. Recompile: `make clean && make`

**Note:** Smaller quanta provide more frequent context switches but increase overhead. Larger quanta reduce overhead but may cause processes to wait longer.

### Timeline Instrumentation

When compiled with `-DDEBUG=1` (or using `make debug`), the scheduler records all context switch events:

- **Zero Overhead When Disabled**: All instrumentation code is conditionally compiled with `#if DEBUG`, ensuring no performance impact in production builds
- **Signal-Safe Recording**: Events are recorded in the main loop, never from signal handlers (no printing or complex operations in handlers)
- **Dynamic Storage**: Events are stored in a dynamically resized array that grows as needed
- **Timeline Output**: On exit, a formatted timeline is printed showing all time slices and context switches
- **Accurate Timing**: Uses `clock_gettime(CLOCK_MONOTONIC)` for monotonic, high-resolution timing

### Signal Handling

- Uses `sigaction()` instead of deprecated `signal()` for better control
- Handler is minimal and signal-safe: only sets a volatile flag
- Main loop polls the flag to avoid reentrancy issues
- No signal-unsafe operations (like `printf()`) in signal handlers

### Process Management

- **Process Creation**: Each command is forked, then the child stops itself with `SIGSTOP` before `execvp()`
- **Process Control**:
  - `SIGCONT` resumes execution (moves from READY to RUNNING)
  - `SIGSTOP` suspends execution (moves from RUNNING to READY)
  - `SIGTERM` is sent during cleanup to terminate remaining processes
- **Process Completion**: `waitpid()` with `WNOHANG` periodically checks for finished processes
- **State Tracking**: Each process maintains READY, RUNNING, or FINISHED state

### Data Structures

- **Ready Queue**: Circular linked list of processes waiting to run
- **Current Process**: Pointer to the currently running process
- **Timeline Events**: Dynamically resized array storing context switch events (DEBUG builds only)

## Limitations

- **User-Space Only**: This is a user-space scheduler and cannot preempt kernel-level operations
- **System Call Behavior**: Processes can still consume CPU during blocking system calls (though they appear stopped)
- **Not Real-Time**: Not suitable for real-time applications requiring strict timing guarantees
- **Educational Purpose**: Designed for educational/demonstration purposes to understand scheduling concepts
- **Single Machine**: Runs on a single machine and cannot distribute processes across multiple systems

## Troubleshooting

### Process Not Starting

- **Check command path**: Ensure commands are in `PATH` or use absolute paths
- **Check permissions**: Verify you have execute permissions for the commands
- **Check syntax**: Ensure commands are properly quoted when using command-line arguments

### Timeline Not Appearing

- **Build with DEBUG**: Make sure you compiled with `make debug` or `-DDEBUG=1`
- **Check output**: Timeline prints at the end, after all processes finish

### Processes Not Switching

- **Check timer**: Verify the time quantum is set correctly
- **Check signals**: Ensure `SIGALRM` is not being blocked or ignored
- **Check process states**: Verify processes are properly transitioning between READY and RUNNING

### Compilation Errors

- **Check compiler**: Ensure you have GCC or a compatible C compiler installed
- **Check POSIX support**: Verify your system supports POSIX timers and signals
- **Check standard library**: Ensure standard C library with POSIX extensions is available

## License

This code is provided as-is for educational purposes.

