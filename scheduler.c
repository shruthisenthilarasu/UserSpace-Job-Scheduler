/*
 * User-Space Process Scheduler
 * Implements Round-Robin scheduling with time slicing using SIGALRM
 */

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <signal.h>
#include <sys/time.h>
#include <errno.h>
#include <time.h>

/* Enable timeline instrumentation */
#ifndef DEBUG
#define DEBUG 0
#endif

/* Process states */
typedef enum {
    READY,
    RUNNING,
    FINISHED
} process_state_t;

/* Process structure */
typedef struct process {
    pid_t pid;                  /* Process ID */
    char **argv;                /* Command and arguments */
    process_state_t state;      /* Current state */
    int exit_status;            /* Exit status when finished */
    struct process *next;        /* Next process in queue */
} process_t;

/* Context switch event for timeline instrumentation */
typedef struct {
    long timestamp_ms;          /* Milliseconds since scheduler start */
    pid_t pid_out;              /* PID switched out (0 if none) */
    pid_t pid_in;               /* PID switched in (0 if none) */
} context_switch_event_t;

/* Global variables */
static process_t *ready_queue = NULL;  /* Ready queue (circular linked list) */
static process_t *current_process = NULL;  /* Currently running process */
static volatile sig_atomic_t alarm_received = 0;  /* Signal-safe flag */
static int time_quantum_ms = 100;  /* Time quantum in milliseconds */

/* Timeline instrumentation */
#if DEBUG
static context_switch_event_t *timeline_events = NULL;
static size_t timeline_capacity = 0;
static size_t timeline_count = 0;
static struct timespec start_time;
#endif

/* Function prototypes */
static void sigalrm_handler(int sig);
static void setup_timer(void);
static process_t *create_process(char **argv);
static void add_to_queue(process_t *proc);
static void remove_from_queue(process_t *proc);
static void start_process(process_t *proc);
static void stop_process(process_t *proc);
static void schedule_next(void);
static void cleanup_all_processes(void);
static void check_finished_processes(void);
static void print_scheduling_decision(process_t *proc, const char *action);
static void print_exit_status(process_t *proc);
static char **parse_command(char *cmd);
static void free_argv(char **argv);
static void free_process(process_t *proc);
#if DEBUG
static long get_timestamp_ms(void);
static void record_context_switch(pid_t pid_out, pid_t pid_in);
static void init_timeline(void);
static void print_timeline(void);
static void cleanup_timeline(void);
#endif

/*
 * SIGALRM handler - called periodically to trigger context switch
 */
static void sigalrm_handler(int sig) {
    (void)sig;  /* Suppress unused parameter warning */
    alarm_received = 1;  /* Set flag for main loop to check */
}

/*
 * Setup periodic timer using setitimer()
 */
static void setup_timer(void) {
    struct sigaction sa;
    struct itimerval timer;

    /* Install signal handler */
    sa.sa_handler = sigalrm_handler;
    sigemptyset(&sa.sa_mask);
    sa.sa_flags = 0;
    if (sigaction(SIGALRM, &sa, NULL) == -1) {
        perror("sigaction");
        exit(EXIT_FAILURE);
    }

    /* Configure timer: 100ms interval */
    timer.it_value.tv_sec = 0;
    timer.it_value.tv_usec = time_quantum_ms * 1000;  /* Convert ms to microseconds */
    timer.it_interval.tv_sec = 0;
    timer.it_interval.tv_usec = time_quantum_ms * 1000;

    if (setitimer(ITIMER_REAL, &timer, NULL) == -1) {
        perror("setitimer");
        exit(EXIT_FAILURE);
    }
}

/*
 * Create a new process structure
 */
static process_t *create_process(char **argv) {
    process_t *proc = malloc(sizeof(process_t));
    if (!proc) {
        perror("malloc");
        return NULL;
    }

    proc->pid = 0;  /* Will be set after fork */
    proc->argv = argv;
    proc->state = READY;
    proc->exit_status = 0;
    proc->next = NULL;

    return proc;
}

/*
 * Add process to ready queue (circular linked list)
 */
static void add_to_queue(process_t *proc) {
    if (!ready_queue) {
        /* First process in queue */
        ready_queue = proc;
        proc->next = proc;  /* Circular: points to itself */
    } else {
        /* Insert after ready_queue */
        proc->next = ready_queue->next;
        ready_queue->next = proc;
        ready_queue = proc;  /* Update tail */
    }
}

/*
 * Remove process from queue
 */
static void remove_from_queue(process_t *proc) {
    if (!proc || !ready_queue) {
        return;
    }

    /* If only one process in queue */
    if (ready_queue == proc && proc->next == proc) {
        ready_queue = NULL;
        proc->next = NULL;
        return;
    }

    /* Find the process before proc */
    process_t *prev = ready_queue;
    while (prev->next != proc) {
        prev = prev->next;
        if (prev == ready_queue) {
            /* Process not found in queue */
            return;
        }
    }

    /* Remove proc from circular list */
    prev->next = proc->next;
    if (ready_queue == proc) {
        ready_queue = prev;  /* Update tail if needed */
    }
    proc->next = NULL;
}

/*
 * Start a process (send SIGCONT)
 */
static void start_process(process_t *proc) {
    if (proc && proc->pid > 0 && proc->state == READY) {
        if (kill(proc->pid, SIGCONT) == -1) {
            perror("kill SIGCONT");
        } else {
            proc->state = RUNNING;
            current_process = proc;
            print_scheduling_decision(proc, "STARTED");
        }
    }
}

/*
 * Stop a process (send SIGSTOP)
 */
static void stop_process(process_t *proc) {
    if (proc && proc->pid > 0 && proc->state == RUNNING) {
        if (kill(proc->pid, SIGSTOP) == -1) {
            perror("kill SIGSTOP");
        } else {
            proc->state = READY;
            print_scheduling_decision(proc, "STOPPED");
        }
    }
}

/*
 * Schedule next process in Round-Robin fashion
 */
static void schedule_next(void) {
#if DEBUG
    pid_t pid_out = 0;
    pid_t pid_in = 0;
#endif

    /* Stop current process if running */
    if (current_process && current_process->state == RUNNING) {
#if DEBUG
        pid_out = current_process->pid;
#endif
        stop_process(current_process);
    }

    /* Check for finished processes */
    check_finished_processes();

    /* Find next ready process */
    if (!ready_queue) {
        current_process = NULL;
#if DEBUG
        record_context_switch(pid_out, 0);
#endif
        return;
    }

    /* Start from next process after current (or first if no current) */
    process_t *next = current_process ? current_process->next : ready_queue->next;
    
    /* Find next ready process */
    process_t *start = next;
    do {
        if (next->state == READY) {
#if DEBUG
            pid_in = next->pid;
#endif
            start_process(next);
#if DEBUG
            record_context_switch(pid_out, pid_in);
#endif
            return;
        }
        next = next->next;
    } while (next != start);

    /* No ready process found */
    current_process = NULL;
#if DEBUG
    record_context_switch(pid_out, 0);
#endif
}

/*
 * Check for finished processes and remove them from queue
 */
static void check_finished_processes(void) {
    if (!ready_queue) {
        return;
    }

    process_t *proc = ready_queue->next;
    process_t *start = proc;
    process_t *to_remove = NULL;

    do {
        if (proc->state != FINISHED && proc->pid > 0) {
            int status;
            pid_t result = waitpid(proc->pid, &status, WNOHANG);
            
            if (result == proc->pid) {
                /* Process has finished */
                proc->state = FINISHED;
                if (WIFEXITED(status)) {
                    proc->exit_status = WEXITSTATUS(status);
                } else if (WIFSIGNALED(status)) {
                    proc->exit_status = WTERMSIG(status) + 128;
                }
                print_exit_status(proc);
                to_remove = proc;
            } else if (result == -1) {
                /* Error checking process */
                perror("waitpid");
            }
        } else if (proc->state == FINISHED) {
            to_remove = proc;
        }

        proc = proc->next;

        /* Remove finished process */
        if (to_remove) {
            process_t *next_proc = to_remove->next;
            remove_from_queue(to_remove);
            
            /* If current_process was removed, clear it */
            if (current_process == to_remove) {
                current_process = NULL;
            }
            
            free_process(to_remove);
            to_remove = NULL;
            
            /* Continue from next process */
            if (ready_queue) {
                proc = next_proc;
                start = proc;
            } else {
                break;  /* Queue is empty */
            }
        }
    } while (ready_queue && proc != start);
}

/*
 * Print scheduling decision
 */
static void print_scheduling_decision(process_t *proc, const char *action) {
    if (proc && proc->argv && proc->argv[0]) {
        printf("[SCHEDULER] Process %d (%s) %s\n", 
               proc->pid, proc->argv[0], action);
    }
}

/*
 * Print exit status
 */
static void print_exit_status(process_t *proc) {
    if (proc && proc->argv && proc->argv[0]) {
        printf("[SCHEDULER] Process %d (%s) FINISHED with exit status %d\n",
               proc->pid, proc->argv[0], proc->exit_status);
    }
}

/*
 * Parse command string into argv array
 */
static char **parse_command(char *cmd) {
    /* Count arguments */
    int argc = 0;
    char *p = cmd;
    int in_word = 0;

    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\n') {
            if (in_word) {
                in_word = 0;
            }
        } else {
            if (!in_word) {
                argc++;
                in_word = 1;
            }
        }
        p++;
    }

    if (argc == 0) {
        return NULL;
    }

    /* Allocate argv array */
    char **argv = malloc((argc + 1) * sizeof(char *));
    if (!argv) {
        perror("malloc");
        return NULL;
    }

    /* Parse arguments */
    argc = 0;
    p = cmd;
    in_word = 0;
    char *start = NULL;

    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\n') {
            if (in_word) {
                *p = '\0';
                argv[argc++] = start;
                in_word = 0;
            }
        } else {
            if (!in_word) {
                start = p;
                in_word = 1;
            }
        }
        p++;
    }

    if (in_word) {
        argv[argc++] = start;
    }
    argv[argc] = NULL;

    return argv;
}

/*
 * Free argv array
 */
static void free_argv(char **argv) {
    if (argv) {
        free(argv);
    }
}

/*
 * Free process structure
 */
static void free_process(process_t *proc) {
    if (proc) {
        if (proc->argv) {
            free_argv(proc->argv);
        }
        free(proc);
    }
}

#if DEBUG
/*
 * Get current timestamp in milliseconds since start
 */
static long get_timestamp_ms(void) {
    struct timespec current;
    if (clock_gettime(CLOCK_MONOTONIC, &current) == -1) {
        perror("clock_gettime");
        return 0;
    }
    
    long elapsed_ms = (current.tv_sec - start_time.tv_sec) * 1000 +
                      (current.tv_nsec - start_time.tv_nsec) / 1000000;
    return elapsed_ms;
}

/*
 * Record a context switch event
 */
static void record_context_switch(pid_t pid_out, pid_t pid_in) {
    /* Expand array if needed */
    if (timeline_count >= timeline_capacity) {
        size_t new_capacity = timeline_capacity == 0 ? 64 : timeline_capacity * 2;
        context_switch_event_t *new_events = realloc(timeline_events, 
                                                      new_capacity * sizeof(context_switch_event_t));
        if (!new_events) {
            perror("realloc");
            return;
        }
        timeline_events = new_events;
        timeline_capacity = new_capacity;
    }

    /* Record event */
    timeline_events[timeline_count].timestamp_ms = get_timestamp_ms();
    timeline_events[timeline_count].pid_out = pid_out;
    timeline_events[timeline_count].pid_in = pid_in;
    timeline_count++;
}

/*
 * Initialize timeline instrumentation
 */
static void init_timeline(void) {
    if (clock_gettime(CLOCK_MONOTONIC, &start_time) == -1) {
        perror("clock_gettime");
        start_time.tv_sec = 0;
        start_time.tv_nsec = 0;
    }
    timeline_events = NULL;
    timeline_capacity = 0;
    timeline_count = 0;
}

/*
 * Print formatted timeline
 */
static void print_timeline(void) {
    if (timeline_count == 0) {
        return;
    }

    printf("\n[SCHEDULER] === Scheduling Timeline ===\n");
    printf("Time (ms)  | PID Out | PID In  | Time Slice\n");
    printf("-----------+---------+---------+------------\n");

    for (size_t i = 0; i < timeline_count; i++) {
        long slice_start = i > 0 ? timeline_events[i-1].timestamp_ms : 0;
        long slice_end = timeline_events[i].timestamp_ms;
        
        printf("%10ld |", timeline_events[i].timestamp_ms);
        
        if (timeline_events[i].pid_out > 0) {
            printf(" %7d |", (int)timeline_events[i].pid_out);
        } else {
            printf("    (none) |");
        }
        
        if (timeline_events[i].pid_in > 0) {
            printf(" %7d |", (int)timeline_events[i].pid_in);
        } else {
            printf("    (none) |");
        }
        
        /* Show time slice for the process that was running before the switch */
        if (timeline_events[i].pid_out > 0) {
            printf(" %ld-%ldms (PID %d)\n", 
                   slice_start, slice_end, (int)timeline_events[i].pid_out);
        } else if (slice_start < slice_end) {
            printf(" %ld-%ldms (idle)\n", slice_start, slice_end);
        } else {
            printf(" (context switch)\n");
        }
    }

    /* Show final time slice if there's a running process */
    if (timeline_count > 0 && timeline_events[timeline_count - 1].pid_in > 0) {
        long final_start = timeline_events[timeline_count - 1].timestamp_ms;
        long final_end = get_timestamp_ms();
        if (final_end > final_start) {
            printf("%10ld |", final_end);
            printf("    (end) |");
            printf(" %7d |", (int)timeline_events[timeline_count - 1].pid_in);
            printf(" %ld-%ldms (PID %d)\n", 
                   final_start, final_end, 
                   (int)timeline_events[timeline_count - 1].pid_in);
        }
    }

    printf("[SCHEDULER] === End Timeline ===\n\n");
}

/*
 * Cleanup timeline data structures
 */
static void cleanup_timeline(void) {
    if (timeline_events) {
        free(timeline_events);
        timeline_events = NULL;
    }
    timeline_capacity = 0;
    timeline_count = 0;
}
#endif

/*
 * Cleanup all processes
 */
static void cleanup_all_processes(void) {
    /* Stop timer */
    struct itimerval timer = {0};
    setitimer(ITIMER_REAL, &timer, NULL);

    /* Stop current process */
    if (current_process && current_process->state == RUNNING) {
        stop_process(current_process);
    }

#if DEBUG
    /* Print timeline before cleanup */
    print_timeline();
#endif

    /* Kill all processes */
    process_t *proc = ready_queue;
    if (proc) {
        process_t *start = proc->next;
        do {
            if (proc->pid > 0 && proc->state != FINISHED) {
                kill(proc->pid, SIGTERM);
                waitpid(proc->pid, NULL, 0);
            }
            process_t *next = proc->next;
            free_process(proc);
            proc = next;
        } while (proc != start);
    }

    if (current_process && current_process != ready_queue) {
        free_process(current_process);
    }

#if DEBUG
    cleanup_timeline();
#endif
}

/*
 * Fork and execute a command
 */
static int fork_and_exec(process_t *proc) {
    pid_t pid = fork();
    
    if (pid == -1) {
        perror("fork");
        return -1;
    }

    if (pid == 0) {
        /* Child process: stop immediately, then exec */
        raise(SIGSTOP);
        
        if (execvp(proc->argv[0], proc->argv) == -1) {
            perror("execvp");
            exit(EXIT_FAILURE);
        }
    } else {
        /* Parent process: wait for child to stop */
        int status;
        if (waitpid(pid, &status, WUNTRACED) == -1) {
            perror("waitpid");
            return -1;
        }
        
        if (!WIFSTOPPED(status)) {
            /* Child didn't stop as expected */
            fprintf(stderr, "Warning: child process %d did not stop\n", pid);
            return -1;
        }
        
        proc->pid = pid;
        proc->state = READY;
        return 0;
    }

    return 0;  /* Never reached */
}

/*
 * Read commands from file
 */
static int read_commands_from_file(const char *filename, char ***commands, int *count) {
    FILE *file = fopen(filename, "r");
    if (!file) {
        perror("fopen");
        return -1;
    }

    char **cmd_list = NULL;
    int cmd_count = 0;
    char *line = NULL;
    size_t len = 0;
    ssize_t read;

    while ((read = getline(&line, &len, file)) != -1) {
        /* Remove newline */
        if (read > 0 && line[read - 1] == '\n') {
            line[read - 1] = '\0';
        }

        /* Skip empty lines */
        if (read <= 1 || (read == 2 && line[0] == '\n')) {
            continue;
        }

        /* Allocate space for new command */
        cmd_list = realloc(cmd_list, (cmd_count + 1) * sizeof(char *));
        if (!cmd_list) {
            perror("realloc");
            fclose(file);
            free(line);
            return -1;
        }

        cmd_list[cmd_count] = strdup(line);
        if (!cmd_list[cmd_count]) {
            perror("strdup");
            fclose(file);
            free(line);
            return -1;
        }

        cmd_count++;
    }

    free(line);
    fclose(file);

    *commands = cmd_list;
    *count = cmd_count;
    return 0;
}

/*
 * Main function
 */
int main(int argc, char *argv[]) {
    char **commands = NULL;
    int cmd_count = 0;

    /* Parse arguments */
    if (argc < 2) {
        fprintf(stderr, "Usage: %s <command1> [command2] ... OR %s -f <file>\n", 
                argv[0], argv[0]);
        exit(EXIT_FAILURE);
    }

    if (strcmp(argv[1], "-f") == 0) {
        /* Read commands from file */
        if (argc < 3) {
            fprintf(stderr, "Usage: %s -f <file>\n", argv[0]);
            exit(EXIT_FAILURE);
        }
        if (read_commands_from_file(argv[2], &commands, &cmd_count) == -1) {
            exit(EXIT_FAILURE);
        }
    } else {
        /* Commands from command line arguments */
        cmd_count = argc - 1;
        commands = malloc(cmd_count * sizeof(char *));
        if (!commands) {
            perror("malloc");
            exit(EXIT_FAILURE);
        }
        for (int i = 0; i < cmd_count; i++) {
            commands[i] = strdup(argv[i + 1]);
            if (!commands[i]) {
                perror("strdup");
                exit(EXIT_FAILURE);
            }
        }
    }

    if (cmd_count == 0) {
        fprintf(stderr, "No commands to execute\n");
        exit(EXIT_FAILURE);
    }

    /* Create processes */
    printf("[SCHEDULER] Creating %d process(es)\n", cmd_count);
    for (int i = 0; i < cmd_count; i++) {
        char **proc_argv = parse_command(commands[i]);
        if (!proc_argv) {
            fprintf(stderr, "Invalid command: %s\n", commands[i]);
            continue;
        }

        process_t *proc = create_process(proc_argv);
        if (!proc) {
            free_argv(proc_argv);
            continue;
        }

        /* Fork and exec */
        if (fork_and_exec(proc) == -1) {
            free_process(proc);
            continue;
        }

        /* Add to ready queue */
        add_to_queue(proc);
        printf("[SCHEDULER] Created process %d: %s\n", proc->pid, proc->argv[0]);
    }

    /* Free command strings */
    for (int i = 0; i < cmd_count; i++) {
        free(commands[i]);
    }
    free(commands);

    if (!ready_queue) {
        fprintf(stderr, "No valid processes created\n");
        exit(EXIT_FAILURE);
    }

    /* Initialize timeline instrumentation */
#if DEBUG
    init_timeline();
#endif

    /* Setup timer */
    setup_timer();
    printf("[SCHEDULER] Starting Round-Robin scheduler (quantum: %dms)\n", time_quantum_ms);

    /* Start first process */
    schedule_next();

    /* Main scheduling loop */
    while (ready_queue) {
        /* Check for alarm */
        if (alarm_received) {
            alarm_received = 0;
            schedule_next();
        }

        /* Check for finished processes */
        check_finished_processes();

        /* Small delay to prevent busy waiting */
        usleep(1000);  /* 1ms */
    }

    printf("[SCHEDULER] All processes finished\n");
    cleanup_all_processes();
    return 0;
}

