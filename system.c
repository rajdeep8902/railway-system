#include <stdio.h>
#include <stdlib.h>
#include <pthread.h>
#include <unistd.h>
#include <stdbool.h>
#include <time.h>

#define NUM_PLATFORMS 5
#define NUM_TRAINS 12
#define NUM_APPROACH_LINES 2
#define NUM_DEPARTURE_LINES 2
#define VIRTUAL_START_HOUR 12

// --- Custom Semaphore Implementation ---
typedef struct {
    int value;
    pthread_mutex_t lock;
    pthread_cond_t cv;
} Semaphore;
void sem_init(Semaphore* s, int value) { s->value = value; pthread_mutex_init(&s->lock, NULL); pthread_cond_init(&s->cv, NULL); }
void sem_wait(Semaphore* s) { pthread_mutex_lock(&s->lock); s->value--; if (s->value < 0) pthread_cond_wait(&s->cv, &s->lock); pthread_mutex_unlock(&s->lock); }
void sem_post(Semaphore* s) { pthread_mutex_lock(&s->lock); s->value++; if (s->value <= 0) pthread_cond_signal(&s->cv); pthread_mutex_unlock(&s->lock); }
void sem_destroy(Semaphore* s) { pthread_mutex_destroy(&s->lock); pthread_cond_destroy(&s->cv); }


// --- Global Simulation Clock & State ---
time_t real_start_time;
Semaphore approach_lines[2];
Semaphore departure_lines[2];
bool platform_busy[NUM_PLATFORMS] = {false};
int waiting_for_platform[2][2] = {{0}};
pthread_mutex_t station_lock;
pthread_cond_t platform_cond[2][2];

// --- Enums and Structs ---
typedef enum { UP, DOWN } Direction;
const char* DIRECTION_NAMES[] = {"UP", "DOWN"};
typedef enum { EXPRESS_PASS, EXPRESS_HALT, LOCAL_STOP } TrainBehavior;
const char* BEHAVIOR_NAMES[] = {"EXPRESS_PASS", "EXPRESS_HALT", "LOCAL_STOP"};
typedef enum { UP_ONLY, DOWN_ONLY, MIXED } PlatformType;
// --- UPDATED PLATFORM LAYOUT ---
const PlatformType PLATFORM_MAP[NUM_PLATFORMS] = {UP_ONLY, UP_ONLY, MIXED, DOWN_ONLY, DOWN_ONLY};

typedef struct {
    int id; Direction direction; TrainBehavior behavior;
    double scheduled_arrival_min, scheduled_departure_min;
    double time_entered_approach, time_docked, time_entered_departure, actual_departure;
    int platform_used; bool dispatched;
} Train;

// --- Helper Functions ---
void format_time(char* buffer, size_t len, double elapsed_minutes) {
    int total_seconds = (int)(elapsed_minutes * 60);
    int hour = VIRTUAL_START_HOUR + (total_seconds / 3600);
    int minute = (total_seconds % 3600) / 60;
    int second = total_seconds % 60;
    snprintf(buffer, len, "%02d:%02d:%02d", hour, minute, second);
}
double get_elapsed_minutes() { return difftime(time(NULL), real_start_time); }

// --- UPDATED FIND PLATFORM LOGIC ---
int find_platform(Direction dir) {
    // Check dedicated platforms first
    for (int i = 0; i < NUM_PLATFORMS; i++) {
        if (!platform_busy[i]) {
            if ((dir == UP && PLATFORM_MAP[i] == UP_ONLY) || (dir == DOWN && PLATFORM_MAP[i] == DOWN_ONLY)) {
                return i;
            }
        }
    }
    // If no dedicated platform is free, check for a mixed one
    for (int i = 0; i < NUM_PLATFORMS; i++) {
        if (!platform_busy[i] && PLATFORM_MAP[i] == MIXED) {
            return i;
        }
    }
    return -1; // No suitable platform found
}


// --- Main Thread Logic ---
void* train_thread(void* args) {
    Train* train = (Train*)args;
    char time_buf[10];
    char train_desc[100];
    snprintf(train_desc, sizeof(train_desc), "Train %2d (%s %-12s)", train->id, DIRECTION_NAMES[train->direction], BEHAVIOR_NAMES[train->behavior]);

    sem_wait(&approach_lines[train->direction]);
    train->time_entered_approach = get_elapsed_minutes();
    format_time(time_buf, sizeof(time_buf), train->time_entered_approach);
    printf("[%s] %s -> Entered APPROACH zone.\n", time_buf, train_desc);
    sleep(1);

    pthread_mutex_lock(&station_lock);
    format_time(time_buf, sizeof(time_buf), get_elapsed_minutes());
    printf("[%s] %s -> Arrived at station, needs platform.\n", time_buf, train_desc);
    
    bool is_express = (train->behavior != LOCAL_STOP);
    waiting_for_platform[train->direction][is_express]++;
    int platform_idx = -1;
    while ((platform_idx = find_platform(train->direction)) == -1 || (!is_express && waiting_for_platform[train->direction][1] > 0)) {
        pthread_cond_wait(&platform_cond[train->direction][is_express], &station_lock);
    }
    
    sem_post(&approach_lines[train->direction]);
    
    waiting_for_platform[train->direction][is_express]--;
    platform_busy[platform_idx] = true;
    train->platform_used = platform_idx + 1;
    train->time_docked = get_elapsed_minutes();
    format_time(time_buf, sizeof(time_buf), train->time_docked);
    printf("[%s] ✅ %s -> DOCKED on Platform %d. (Approach line freed)\n", time_buf, train_desc, train->platform_used);
    pthread_mutex_unlock(&station_lock);

    double halt_duration_min;
    if (train->behavior == EXPRESS_HALT) halt_duration_min = 10.0;
    else if (train->behavior == LOCAL_STOP) halt_duration_min = 2.0;
    else halt_duration_min = 1.0;
    sleep(halt_duration_min);

    double time_after_halt = get_elapsed_minutes();
    if (time_after_halt < train->scheduled_departure_min) {
        double wait_needed = train->scheduled_departure_min - time_after_halt;
        format_time(time_buf, sizeof(time_buf), get_elapsed_minutes());
        printf("[%s] %s -> Finished halt, must wait %.1f min for scheduled departure.\n",
               time_buf, train_desc, wait_needed);
        usleep(wait_needed * 1000000);
    }

    sem_wait(&departure_lines[train->direction]);
    train->time_entered_departure = get_elapsed_minutes();
    
    pthread_mutex_lock(&station_lock);
    platform_busy[platform_idx] = false;
    format_time(time_buf, sizeof(time_buf), train->time_entered_departure);
    printf("[%s] %s -> Left platform, entered DEPARTURE zone.\n", time_buf, train_desc);
    if (waiting_for_platform[UP][1] > 0) pthread_cond_broadcast(&platform_cond[UP][1]);
    else if (waiting_for_platform[DOWN][1] > 0) pthread_cond_broadcast(&platform_cond[DOWN][1]);
    else if (waiting_for_platform[UP][0] > 0) pthread_cond_broadcast(&platform_cond[UP][0]);
    else if (waiting_for_platform[DOWN][0] > 0) pthread_cond_broadcast(&platform_cond[DOWN][0]);
    pthread_mutex_unlock(&station_lock);

    sleep(1);
    
    train->actual_departure = get_elapsed_minutes();
    format_time(time_buf, sizeof(time_buf), train->actual_departure);
    printf("[%s] %s -> Exited system.\n", time_buf, train_desc);
    return NULL;
}


int main() {
    Train schedule[NUM_TRAINS];
    Train base_schedule[NUM_TRAINS] = {
        {1, UP, LOCAL_STOP, 1},
        {2, DOWN, EXPRESS_HALT, 2},
        {3, UP, EXPRESS_PASS, 3},
        {4, DOWN, LOCAL_STOP, 4},
        {5, UP, EXPRESS_HALT, 4},
        {6, DOWN, EXPRESS_HALT, 5},
        {7, UP, LOCAL_STOP, 5},
        {8, DOWN, LOCAL_STOP, 6},
        {9, UP, EXPRESS_HALT, 7},
        {10, UP, LOCAL_STOP, 8},
        {11, DOWN, EXPRESS_PASS, 9},
        {12, DOWN, LOCAL_STOP, 10}
    };
    
    for (int i = 0; i < NUM_TRAINS; i++) {
        schedule[i] = base_schedule[i];
        double halt = 0;
        if (schedule[i].behavior == EXPRESS_HALT) halt = 10.0;
        else if (schedule[i].behavior == LOCAL_STOP) halt = 2.0;
        else if (schedule[i].behavior == EXPRESS_PASS) halt = 1.0;
        schedule[i].scheduled_departure_min = schedule[i].scheduled_arrival_min + halt;
    }
    
    pthread_t threads[NUM_TRAINS];
    real_start_time = time(NULL);
    int dispatched_count = 0;
    char time_buf[10];
    
    sem_init(&approach_lines[UP], NUM_APPROACH_LINES); sem_init(&approach_lines[DOWN], NUM_APPROACH_LINES);
    sem_init(&departure_lines[UP], NUM_DEPARTURE_LINES); sem_init(&departure_lines[DOWN], NUM_DEPARTURE_LINES);
    pthread_mutex_init(&station_lock, NULL);
    for(int i=0; i<2; i++) for(int j=0; j<2; j++) pthread_cond_init(&platform_cond[i][j], NULL);

    format_time(time_buf, sizeof(time_buf), get_elapsed_minutes());
    printf("[%s] Station system is online. Dispatching trains...\n\n", time_buf);
    
    while(dispatched_count < NUM_TRAINS) {
        for (int i = 0; i < NUM_TRAINS; i++) {
            if (!schedule[i].dispatched && get_elapsed_minutes() >= schedule[i].scheduled_arrival_min) {
                schedule[i].dispatched = true;
                pthread_create(&threads[i], NULL, train_thread, &schedule[i]);
                dispatched_count++;
            }
        }
        usleep(100000);
    }

    for (int i = 0; i < NUM_TRAINS; i++) pthread_join(threads[i], NULL);

    printf("\n--- FINAL PERFORMANCE REPORT ---\n");
    printf("ID | Train Type      | Dir | Sched Arr | Sched Dep | Actual Arr | Actual   | Actual Dep | Actual Dep | Total Delay\n");
    printf("   |                 |     | (Station) | (Station) | (Approach) | Dock     | (Platform) | (System)   | (min)\n");
    printf("---|-----------------|-----|-----------|-----------|------------|----------|------------|------------|------------\n");

    for (int i = 0; i < NUM_TRAINS; i++) {
        Train t = schedule[i];
        char eta_buf[10], edt_buf[10], appr_buf[10], dock_buf[10], dep_buf[10], adt_buf[10];
        format_time(eta_buf, sizeof(eta_buf), t.scheduled_arrival_min);
        format_time(edt_buf, sizeof(edt_buf), t.scheduled_departure_min);
        format_time(appr_buf, sizeof(appr_buf), t.time_entered_approach);
        format_time(dock_buf, sizeof(dock_buf), t.time_docked);
        format_time(dep_buf, sizeof(dep_buf), t.time_entered_departure);
        format_time(adt_buf, sizeof(adt_buf), t.actual_departure);
        double total_delay = t.actual_departure - t.scheduled_departure_min;

        printf("%-2d | %-15s | %-3s | %s   | %s   | %s   | %s | %s   | %s   | %-5.1f %s\n",
                t.id, BEHAVIOR_NAMES[t.behavior], DIRECTION_NAMES[t.direction],
                eta_buf, edt_buf, appr_buf, dock_buf, dep_buf, adt_buf,
                total_delay, total_delay > 0.1 ? "(DELAYED)" : "");
    }

    sem_destroy(&approach_lines[UP]); sem_destroy(&approach_lines[DOWN]);
    sem_destroy(&departure_lines[UP]); sem_destroy(&departure_lines[DOWN]);
    pthread_mutex_destroy(&station_lock);
    for(int i=0; i<2; i++) for(int j=0; j<2; j++) pthread_cond_destroy(&platform_cond[i][j]);

    return 0;
}
