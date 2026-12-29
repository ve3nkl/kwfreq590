// ----------------------------------------------------------------------------------
//
// kwfreq590 - version 0.1
//
// Example of usage:
//   1) Turn on TS-590SG, connect your SDR and launch SDRAngel.
//   2) Run:
//      kwfreq590 -d /dev/ttyUSB0 -b 14050000
// This specifies serail decvice USB for CAT control as /dev/ttyUSB0 and uses 
// 14.050 MHz as central frequency (should match frequency in the middle of 
// the SDRAngel spectrum/waterfall display.
//
// ----------------------------------------------------------------------------------
//
// This program is written to be part of the panadapter solution for Kenwood TS-590SG
// transeiver. An SDR is connected to the radio's DRV output configured to be used 
// to connect a secondary receiver. An SDR is controlled by a Linux computer with 
// AngelSDR software running. It can be configured to be used as a panadapter.
// This program connects to the TS-590SG CAT interface and instructs the radio to
// submit new frequency values each time the frequency knob is turned. The program
// then prepares and sends this information using SDRAngel API to drive the current
// frequency marker so that it is moved in sync with the rig's turning knob.
//
// This program is designed to perform the changes as quick as possible so that 
// finding signals on the watrefall display by rotating the rig's knob is fast 
// and reliable.  
//
// ----------------------------------------------------------------------------------
//
// Technical notes:
//   Two threads are used, one to monitor tranceiver frequency changes and the other
//   one to relaclulate a new offset from the base frequency and send it to SDRAngel
//   using json API. It is assumed that SDRAngel API is available on 127.0.0.1:8091 
//   
// ----------------------------------------------------------------------------------
//
// (c) Copyright Nikolai VE3NKL, 2026
//
// ----------------------------------------------------------------------------------

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <fcntl.h>
#include <errno.h>
#include <limits.h>
#include <termios.h>
#include <unistd.h>
#include <argp.h>
#include <stdbool.h>
#include <signal.h>
#include <stdatomic.h>
#include <pthread.h>
#include <time.h>
#include <curl/curl.h>

// These structures and functions are for parsing arguments passed to the executable
static char doc[] = "Syncing frequency in AngelSDR with a VFO frequency in TS-590SG";
static char args_doc[] = "[CAT-serial-device]";

struct arguments {
  char *serial_device_name;
  long base_frequency;
  bool verbose;
};

static struct argp_option options[] = {
  /* Mandatory value: -d DEVICE or --device=DEVICE */
  {"device", 'd', "DEVICE", 0, "Serial Device name"},
  {"base_frequency", 'b', "BASE", 0, "Base Frequency"},
  {"verbose", 'v', 0, 0, "Verbose output"},
  {0},
};

struct arguments arguments = { .serial_device_name = "", .base_frequency = 0, .verbose = false };

/* Safely parse a string into a long */
static bool parse_long(const char *str, long *out_val) {
  
    // Make sure not empy
    if (str == NULL || *str == '\0') {
        return false;
    }
    
    char *endptr;
    errno = 0; // Must reset errno before calling strtol
    long val = strtol(str, &endptr, 10);

    // Check if any digits were actually parsed
    if (endptr == str) {
        return false;
    }

    // Check for overflow or underflow
    if (errno == ERANGE && (val == LONG_MAX || val == LONG_MIN)) {
        return false;
    }

    // Reject if any unexpected characters remain
    if (*endptr != '\0') {
        return false;
    }

    *out_val = val;
    return true;
}

// Parse the options
static error_t parse_opt(int key, char *arg, struct argp_state *state) {
    struct arguments *arguments = state->input;
    
    long base;

    switch (key) {
        case 'd':
            /* 'arg' is guaranteed to be non-NULL here */
            arguments->serial_device_name = arg;
            break;
        case 'b':
            /* 'arg' will be NULL if no value was provided */
            if (arg != NULL) {
              if (parse_long(arg, &base)) {
                arguments->base_frequency = base;
              } else {
                return EINVAL;
              }
            }
            break;
        case 'v':
            /* 'arg' will be NULL if no value was provided */
            arguments->verbose = true;
            break;
        default:
            return ARGP_ERR_UNKNOWN;
    }
    return 0;
}

static struct argp argp = {options, parse_opt, args_doc, doc};

volatile sig_atomic_t stop_requested = 0;

_Atomic long frequency = 0; 

// Intercept Control-C
void handle_sigint(int sig) {
  printf("\nSignal %d (Ctrl+C) received. Cleaning up...\n", sig);
  stop_requested = 1;
}

// Suppress printing SDRangel's JSON response to stdout on every update
size_t discard_response(void *ptr, size_t size, size_t nmemb, void *userdata) {
    return size * nmemb;
}

// Parellel thread using the extracted last frequency value
static void *consumer(void *arg) {
  struct timespec ts;
  ts.tv_sec = 0;             // Whole seconds
  ts.tv_nsec = 2000000L;     // Nanoseconds (2,000,000 ns = 2 ms)
  
  CURL *curl;
  CURLcode res;
  char json_payload[256];
  
  const char *host = "127.0.0.1";
  int port = 8091;
  const char *endpoint = "/sdrangel/deviceset/0/channel/0/settings";
  char url[128];
  snprintf(url, sizeof(url), "http://%s:%d%s", host, port, endpoint);

  curl_global_init(CURL_GLOBAL_ALL);
  curl = curl_easy_init();

  if (curl) {
    struct curl_slist *headers = NULL;
    headers = curl_slist_append(headers, "Content-Type: application/json");

    // Configure persistent connection settings once
    curl_easy_setopt(curl, CURLOPT_URL, url);
    curl_easy_setopt(curl, CURLOPT_CUSTOMREQUEST, "PATCH");
    curl_easy_setopt(curl, CURLOPT_HTTPHEADER, headers);
    curl_easy_setopt(curl, CURLOPT_WRITEFUNCTION, discard_response);

    long old_last_frequency = 0;
    long last_frequency = 0;
    long offset = 0;
    while (stop_requested == 0) {
      last_frequency = atomic_load_explicit(&frequency, memory_order_relaxed);
      if (arguments.verbose == 1) printf("%ld\n", last_frequency);
      if (old_last_frequency != last_frequency) {
        offset = last_frequency - arguments.base_frequency;
        if ((offset <= 500000) && (offset >= -500000)) {
          snprintf(json_payload, sizeof(json_payload),
          "{\"channelType\": \"AMDemod\", \"AMDemodSettings\": {\"inputFrequencyOffset\": %ld}}",
          offset);
          curl_easy_setopt(curl, CURLOPT_POSTFIELDS, json_payload);
          res = curl_easy_perform(curl);
          if (res != CURLE_OK) {
            printf("Curl request with offset %ld failed: %s\n", offset, curl_easy_strerror(res));
            stop_requested = 1;
            break;
          }
          
        }
        old_last_frequency = last_frequency;
      }
      nanosleep(&ts, NULL);
    }
    
    curl_slist_free_all(headers);
    curl_easy_cleanup(curl);
    
  } else {
    printf("Attempt to initilize Curl library failed, terminating...");
    stop_requested = 1;
  }
  
  curl_global_cleanup();
  return NULL;
}

int main(int argc, char *argv[]) {
  
    signal(SIGINT, handle_sigint); // Make sure we intercept Control-C
    
    argp_parse(&argp, argc, argv, 0, 0, &arguments);
    
    if (*arguments.serial_device_name == '\0') {
      printf("Serial device name was not specified, use mandatory option --device (-d) option.\n"); 
      return 1;
    }
    if (arguments.base_frequency == 0) {
      printf("Valid base frequency value in Hz was not specified, use mandatory option --base_frequency (-b).\n"); 
      return 1;
    }
    
    printf("kwfreq590 will be using the following parameters:\n");
    printf("  Device: %s\n  Base frequency: %ld\n", arguments.serial_device_name, arguments.base_frequency);

    // Open the USB serial port
    int serial_port = open(arguments.serial_device_name, O_RDWR | O_NOCTTY);
    if (serial_port < 0) {
      printf("Attempt to open serial device failed with error %i: %s\n", errno, strerror(errno));
      return 1;
    }

    // Configure the port settings
    struct termios tty;
    if (tcgetattr(serial_port, &tty) != 0) {
        printf("Attempt to obtain attributes failed with error %i: %s\n", errno, strerror(errno));
        close(serial_port);
        return 1;
    }

    // Set 8N1 (8 data bits, No parity, 1 stop bit) and disable flow control
    tty.c_cflag &= ~PARENB;        // Clear parity bit
    tty.c_cflag &= ~CSTOPB;        // 1 stop bit
    tty.c_cflag &= ~CSIZE;         // Clear size bits
    tty.c_cflag |= CS8;            // 8 bits per byte
    tty.c_cflag &= ~CRTSCTS;       // Disable RTS/CTS hardware flow control
    tty.c_cflag |= CREAD | CLOCAL; // Turn on READ & ignore ctrl lines

    // Set raw mode (disable canonical line processing and echo)
    tty.c_lflag &= ~(ICANON | ECHO | ECHOE | ISIG);
    tty.c_iflag &= ~(IXON | IXOFF | IXANY); // Turn off software flow control
    tty.c_iflag &= ~(IGNBRK | BRKINT | PARMRK | ISTRIP | INLCR | IGNCR | ICRNL);
    tty.c_oflag &= ~OPOST; // Prevent special interpretation of output bytes

    // Read timeout settings: block until at least 1 byte arrives or 1.0s passes
    tty.c_cc[VTIME] = 10; // Wait for up to 1s (10 deciseconds)
    tty.c_cc[VMIN] = 0;

    // Set Baud Rate to B115200
    cfsetispeed(&tty, B115200);
    cfsetospeed(&tty, B115200);

    // Save tty settings
    if (tcsetattr(serial_port, TCSANOW, &tty) != 0) {
        printf("Attempt to set attributes failed with error %i: %s\n", errno, strerror(errno));
        close(serial_port);
        return 1;
    }

    // Send the AI command to switch Kenwood TS-590SG into temporary frequency monitoring mode
    ssize_t bytes_written = write(serial_port, "AI2;", 4);
    if (bytes_written < 0) {
      printf("Attempt to send a command failed, terminating.\n");
      close(serial_port);
      return 1;
    }

    // Preapre to read rig's data in a loop
    char buf[512];
    int remaining_threshold = 480;
    memset(buf, '\0',sizeof(buf));
    
    char  *current_free_pos = &buf[0];
    int  current_remaining_space = sizeof(buf);
    
    char* semicolon_ptr = NULL;
    int  incomplete_data_size = 0;
    long last_frequency = 0;
    char invalid_frequency[15];
    
    // Start secondary thread
    pthread_t t_consumer;
    if (pthread_create(&t_consumer, NULL, consumer, NULL) != 0) {
      printf("Attempt to create another thread failed, terminating.\n");
      close(serial_port);
      return 1;
    }

    // Read rig's data in a loop
    while (stop_requested == 0) {
      int num_bytes = read(serial_port, current_free_pos, current_remaining_space);

      if (num_bytes < 0) {
          printf("Attempt to reads data from serial device failed with error: %s\n", strerror(errno));
          break;
      } else if (num_bytes > 0) {
        current_free_pos = current_free_pos + num_bytes;
        current_remaining_space = current_remaining_space - num_bytes;
        
        // Try to find the most recent semicolon
        semicolon_ptr = NULL;
        last_frequency = 0;
        if (current_free_pos - buf >= 14) {
          for (char* cptr = current_free_pos - 1; cptr >= current_free_pos - 14; cptr--) {
            if (*cptr == ';') {
              semicolon_ptr = cptr;
              break;
            }
          }
        }
        
        // Semicoln was found, try to extract the last frequency
        if (semicolon_ptr != NULL) {
          if ((semicolon_ptr - buf >= 13) && (*(semicolon_ptr - 13) == 'F')) {
            for (char* lfp = semicolon_ptr - 11; lfp < semicolon_ptr; lfp++) {
              if (*lfp >= '0' && *lfp <= '9') {
                last_frequency = last_frequency * 10 + (*lfp - '0');
              } else {
                if (arguments.verbose == 1) {
                  memcpy(invalid_frequency, semicolon_ptr-13, 14);
                  invalid_frequency[14] = '\0';
                  printf("Received incorrect frequency: %s\n", invalid_frequency);
                }
                last_frequency = 0;
                break;
              }
            }
            if (last_frequency > 0) {
              atomic_store_explicit(&frequency, last_frequency, memory_order_relaxed);
            } 
          }
        }
        
        // See if we can use the buffer (almost) from the beginning
        if (current_remaining_space < remaining_threshold) {
          incomplete_data_size = 0;
          if (semicolon_ptr != NULL) {
            incomplete_data_size = current_free_pos - semicolon_ptr - 1;
            if (incomplete_data_size > 0) {
              memcpy(&buf[0], semicolon_ptr+1, incomplete_data_size);
            }
          }
          current_free_pos = buf + incomplete_data_size;
          current_remaining_space = sizeof(buf) - incomplete_data_size;
        }
      }
    }

    bytes_written = write(serial_port, "AI0;", 4);
    close(serial_port);
    pthread_join(t_consumer, NULL);
    return 0;
}
