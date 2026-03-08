// Included Libs
#include <pthread.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <curses.h>
#include <unistd.h>
#include <sys/time.h>
#include <time.h>

#include "socket.h"
#include "message.h"
#include "ui.h"

#define CIPHER_KEY 3 // Cipher key, for encyption very basic

// Keep the username in a global so we can access it from the input callback
const char *username;

const char *POLL_INDICATOR = "895387234";      // Key for poll
const char *RESPONSE_INDICATOR = "8749365034"; // Key for vote

// Defining locks
pthread_mutex_t poll_lock = PTHREAD_MUTEX_INITIALIZER;
pthread_mutex_t responses_lock = PTHREAD_MUTEX_INITIALIZER;

// Parent socket definition
int parent_socket = -1;
int server_socket_fd;
int pollCount = 0; // Count for Id
// Lock everywhere as it updates between threads
int poll = 0;

// Poll struct for storing and sending poll data
typedef struct poll
{
  char *title;
  char *username;
  int id;
  char *options[50];
  int optionsLength;
  int responses[50];
  int time;
  bool hasVoted;
} poll_t;

// Lock responses for allPolls
poll_t *allPolls[50]; // All ports
poll_t *global_poll;  // Temp poll while creating it

// P2P connections
int clientConnections[16];   // connect clients, max 16
int numClients = 0;          // num of clients
pthread_t clientThreads[16]; // threads for clients

const int POLLSIZE = 256; // MAX POLL NUM

/**
 * Sleep for a given number of milliseconds
 * \param   ms  The number of milliseconds to sleep for
 */
void sleep_ms(size_t ms)
{
  struct timespec ts;
  size_t rem = ms % 1000;
  ts.tv_sec = (ms - rem) / 1000;
  ts.tv_nsec = rem * 1000000;

  // Sleep repeatedly as long as nanosleep is interrupted
  while (nanosleep(&ts, &ts) != 0)
  {
  }
}
// Caesar Cipher - good enough for basic layer of added security
void caesar_cipher(char *data, int shift)
{
  for (int i = 0; data[i] != '\0'; i++)
  {
    data[i] += shift;
  }
}

// Thread to wait 30s and print poll results bafterwards
void *waitAndPrintPoll(void *ptr)
{
  poll_t *curPoll = (poll_t *)ptr;

  sleep_ms(30000); // 30secs

  ui_display("POLL", "------------------------------");
  ui_display("POLL", "Here are the results from your poll!");
  ui_display("POLL", curPoll->title);
  int max = 0;
  int maxIndex = -1;
  bool tie = false;
  // Determine top option or ties etc
  for (int i = 0; i < curPoll->optionsLength; i++)
  {
    if (curPoll->options[i] != NULL)
    {
      char formattedString[300];
      sprintf(formattedString, "%s: %d", curPoll->options[i], curPoll->responses[i]);
      ui_display("POLL", formattedString);
    }
    if (curPoll->responses[i] > max && tie)
    {
      maxIndex = i;
      max = curPoll->responses[i];
      tie = false;
    }
    else if (curPoll->responses[i] == max && max != 0)
    {
      tie = true;
    }
    else if (curPoll->responses[i] > max)
    {
      max = curPoll->responses[i];
      maxIndex = i;
    }
  }

  // Print the top result
  if (tie)
  {
    ui_display("POLL", "It's a tie! These are the top results: ");
    for (int i = 0; i < curPoll->optionsLength; i++)
    {
      if (curPoll->responses[i] == max)
      {
        char formattedString[300];
        sprintf(formattedString, "%s: %d", curPoll->options[i], curPoll->responses[i]);
        ui_display("POLL", formattedString);
      }
    }
  }
  else if (maxIndex == -1)
  {
    ui_display("POLL", "Your poll recieved no votes :( Try again with more friends");
  }
  else
  {
    ui_display("POLL", "We have a winner! Here's your top response: ");
    char formattedString[300];
    sprintf(formattedString, "%s: %d", curPoll->options[maxIndex], curPoll->responses[maxIndex]);
    ui_display("POLL", formattedString);
  }

  ui_display("POLL", "");
  ui_display("POLL", "------------------------------");

  return NULL;
}

// This function allows a user to recieve their poll and display it to ncursed
void display_poll(const char *message)
{
  poll_t *newPoll = malloc(sizeof(poll_t));
  memset(newPoll, 0, sizeof(poll_t));
  pthread_mutex_lock(&poll_lock);
  // Store poll in global array and assign unique ID
  allPolls[poll] = newPoll;
  newPoll->id = poll; // Assign poll ID BEFORE incrementing
  poll++;             // Now increment
  pthread_mutex_unlock(&poll_lock);

  newPoll->hasVoted = false;

  // Duplicate incoming message for keys
  char *copy = strdup(message);

  char *token = strtok(copy, "~");

  // 0 = POLL_INDICATOR
  token = strtok(NULL, "~"); // username, not needed actually for now.
  char *poll_creator = token;
  newPoll->username = strdup(poll_creator);

  token = strtok(NULL, "~"); // title
  char *title = token;
  newPoll->title = strdup(title);

  // HEader for display
  ui_display("POLL", "------------------------------");
  char formattedString[32];
  sprintf(formattedString, "%s sent a poll!", newPoll->username);
  char idstring[32];
  sprintf(idstring, "%d is the Id of the poll!", newPoll->id);
  ui_display("POLL", formattedString);
  ui_display("POLL", idstring);
  ui_display("POLL", title);

  // Displaying options
  int option_num = 1;

  while ((token = strtok(NULL, "~")) != NULL)
  {
    // Stop when we hit the poll id
    if (strspn(token, "0123456789") == strlen(token))
    { // Janky but works
      break;
    }

    char line[300];
    snprintf(line, sizeof(line), "%d) %s", option_num++, token);
    ui_display("POLL", line);
    newPoll->options[option_num - 1] = strdup(token);
    newPoll->optionsLength++;
  }
  newPoll->id = atoi(strtok(token, "~"));

  newPoll->time = (int)time(NULL);

  ui_display("POLL", "");
  ui_display("POLL", "To vote: /vote <poll_id> <option_number>"); // format
  ui_display("POLL", "------------------------------");

  free(copy); // Not forgetting you this time
}

// Listen for messages from the parent peer/server
void *parentListener(void *arg)
{
  while (1)
  {
    char *message = receive_message(parent_socket);
    caesar_cipher(message, -CIPHER_KEY); // DECRYPTING IMMEDIATELY

    // Re-encrypt for forwarding
  char *forward = strdup(message);
  caesar_cipher(forward, CIPHER_KEY);

    // Send Message to child connections
    for (int i = 0; i < numClients; i++)
    {
      int rc = send_message(clientConnections[i], forward);
      if (rc == -1)
      {
        perror("Failed to send message to child");
        exit(EXIT_FAILURE);
      }
    }

    free(forward); // Yeah forgot it

    //  Read a message from the server
    if (message == NULL)
    {
      perror("Failed to read message from server");
      exit(EXIT_FAILURE);
    }

    // Handle poll messages
    if (strstr(message, POLL_INDICATOR) != NULL)
    {
      display_poll(message);
    }
    // Print choices in parent and child listners
    else if (strstr(message, RESPONSE_INDICATOR))
    {
      char *copy = strdup(message);
      strtok(copy, "~");
      int idcur = atoi(strtok(NULL, "~"));
      int optcur = atoi(strtok(NULL, "~"));

      pthread_mutex_lock(&poll_lock);
      int length = poll;
      pthread_mutex_unlock(&poll_lock);

      for (int i = 0; i < length; i++)
      {
        if (allPolls[i]->id == idcur)
        {
          pthread_mutex_lock(&responses_lock);
          allPolls[i]->responses[optcur - 1]++;
          pthread_mutex_unlock(&responses_lock);
          break;
        }
      }
      free(copy);
      continue; // It hangs without this
    }
    else
    {
      ui_display("", message);
    }

    // Free the message
    free(message);
  }
  return NULL;
}

void *childListener(void *arg)
{
  int socket_fd = *(int *)arg;
  // Listen for messages from the child
  while (1)
  {
    // Send a message to the server/parent
    char *message = receive_message(socket_fd);
    caesar_cipher(message, -CIPHER_KEY);

    //encrypt for sending
    char *forward = strdup(message);
    caesar_cipher(forward, CIPHER_KEY);

    if (parent_socket != -1)
    {
      int rc = send_message(parent_socket, forward);
      if (rc == -1)
      {
        perror("Failed to send message to server");
        exit(EXIT_FAILURE);
      }
    }
    // Send Message to child connections
    for (int i = 0; i < numClients; i++)
    {
      if (clientConnections[i] != socket_fd)
      {
        int rc = send_message(clientConnections[i], forward);
        if (rc == -1)
        {
          perror("Failed to send message to child");
          exit(EXIT_FAILURE);
        }
      }
    }

    free(forward); //Dont forget
    if (message == NULL)
    {
      perror("Failed to read message from server");
      exit(EXIT_FAILURE);
    }

    // Poll handling
    if (strstr(message, POLL_INDICATOR) != NULL)
    {
      display_poll(message);
    }
    else if (strstr(message, RESPONSE_INDICATOR))
    {
      char *copy = strdup(message);
      strtok(copy, "~"); // RESPONSE
      int pid = atoi(strtok(NULL, "~"));
      int opt = atoi(strtok(NULL, "~"));

      pthread_mutex_lock(&poll_lock);
      int length = poll;
      pthread_mutex_unlock(&poll_lock);

      for (int i = 0; i < length; i++)
      {
        if (allPolls[i]->id == pid)
        {
          pthread_mutex_lock(&responses_lock);
          allPolls[i]->responses[opt - 1]++;
          pthread_mutex_unlock(&responses_lock);
          break;
        }
      }
      free(copy);
      continue;
    }
    else
    {
      ui_display("", message);
    }

    // Free the message
    free(message);
  }
  return NULL;
}

// Accept incoming peer connections
void *peerListener(void *arg)
{

  clientConnections[numClients] = -1;
  // Listen for messages from the parent
  while (1)
  {
    clientConnections[numClients] = server_socket_accept(server_socket_fd);
    if (clientConnections[numClients] == -1)
    {
      perror("accept failed");
      exit(EXIT_FAILURE);
    }

    ui_display("HOST", "Client Connected");
    // Create the thread
    pthread_create(&clientThreads[numClients], NULL, childListener, &clientConnections[numClients]);
    numClients++;
  }
  return NULL;
}

// This function sends the created poll to other users
void send_poll(int id)
{
  poll_t *cur_poll = allPolls[id];

  // Start with username + title
  size_t size = strlen(username) + 1 + strlen(cur_poll->title) + 2; // +1 for '~', +1 for '\0' and an extra +1 not to crash
  char *formattedString = malloc(size);
  if (!formattedString)
  {
    perror("malloc");
    exit(1);
  }
  sprintf(formattedString, "%s~%s~", username, cur_poll->title);

  // Append options without seg faulting
  for (int i = 0; cur_poll->options[i] != NULL; i++)
  {
    size_t newSize = strlen(formattedString) + strlen(cur_poll->options[i]) + 2; // +1 for '~', +1 for '\0'
    formattedString = realloc(formattedString, newSize);
    if (!formattedString)
    {
      perror("realloc failed here");
      exit(1);
    }
    strcat(formattedString, cur_poll->options[i]);
    strcat(formattedString, "~");
  }

  char *fullyFormattedString = malloc(strlen(formattedString) + sizeof(int) + strlen(POLL_INDICATOR) + 2);
  sprintf(fullyFormattedString, "%s~%s%d~", POLL_INDICATOR, formattedString, cur_poll->id);

  char *networkCopy = strdup(fullyFormattedString);
  caesar_cipher(networkCopy, CIPHER_KEY);

  // Send Message to our parent connection
  if (parent_socket != -1)
  {

    int rc = send_message(parent_socket, networkCopy);
    if (rc == -1)
    {
      perror("Failed to send message to server");
      exit(EXIT_FAILURE);
    }
  }

  // Send Message to child connections
  for (int i = 0; i < numClients; i++)
  {
    int rc = send_message(clientConnections[i], networkCopy);
    if (rc == -1)
    {
      perror("Failed to send message to child");
      exit(EXIT_FAILURE);
    }
  }
  pthread_t waitForPoll;
  // Start thread to display results after 30s
  if (pthread_create(&waitForPoll, NULL, waitAndPrintPoll, allPolls[cur_poll->id]))
  {
    perror("pthread_create failed");
    exit(2);
  }

  // Free all of everything
  free(formattedString);      // print text
  free(fullyFormattedString); // final text
  free(networkCopy);          // sent text
}

// This func handles /poll, /vote, and chat messages
void input_callback(const char *message)
{
  if (strcmp(message, ":quit") == 0 || strcmp(message, ":q") == 0)
  {
    ui_exit();
  }
  // Poll creation
  if (strcmp(message, "/poll") == 0 && pollCount == 0)
  {
    pthread_mutex_lock(&poll_lock);
    global_poll = malloc(sizeof(poll_t));
    memset(global_poll, 0, sizeof(poll_t));
    global_poll->id = poll; // assign unique poll id, finally dsiplayed id now correctly
    global_poll->hasVoted = false;
    global_poll->optionsLength = 0;
    pollCount = 1; // waiting for poll title
    pthread_mutex_unlock(&poll_lock);

    ui_display("POLL", "Please enter your desired question (256 Char Limit)");
  }
  else if (pollCount == 1)
  { // getting the poll title
    global_poll->title = strdup(message);
    char question[300];
    sprintf(question, "Your poll question: %s", global_poll->title);
    ui_display("POLL", question);
    ui_display("POLL", "Please enter a choice (256 Char Limit) (Once done entering type ':done')");
    pollCount = 2;
  }
  else if (pollCount >= 2) // collecting all options
  {
    if (strcmp(message, ":done") == 0)
    {
      pthread_mutex_lock(&poll_lock);
      allPolls[poll] = global_poll; // add poll to global list
      poll++;
      pthread_mutex_unlock(&poll_lock);

      send_poll(global_poll->id);
      pollCount = 0;
      global_poll = NULL;
      ui_display("POLL", "Please wait 30 sec for the poll to finish, Poll sender can't vote");
    }
    //make sure don't have too many options, and printing nicely
    else
    {
      if (global_poll->optionsLength < 50)
      {
        global_poll->options[global_poll->optionsLength] = strdup(message);
        global_poll->optionsLength++;

        // print the option with the correct number
        char formattedString[300];
        sprintf(formattedString, "%d) %s", global_poll->optionsLength, message);
        ui_display("POLL", formattedString);

        // prompt for the next option
        ui_display("POLL", "Please enter a choice (256 Char Limit) (Once done entering type ':done')");
      }
      else
      {
        ui_display("POLL", "Maximum of 50 options reached!");
      }
    }
  }

  // Voting section
  else if (strstr(message, "/vote") != NULL && strlen(message) >= 9)
  {
    char pollid[2]; //Double digit options (up to 50)
    int index = 6;
    bool validId = false;
    while (message[index] != ' ')
    {
      pollid[index - 6] = message[index];
      index++;
    }
    int pollidInt = atoi(pollid);

    pthread_mutex_lock(&poll_lock);
    int length = poll;
    pthread_mutex_unlock(&poll_lock);

    for (int i = 0; i < length; i++)
    {
      if (allPolls[i]->id == pollidInt)
      {
        validId = true;
        char *notConst = strdup(message);
        char *token = notConst + index;
        int response = atoi(token);
        if (allPolls[i]->hasVoted == true)
        {
          ui_display("POLL", "Voting permitted only once");
          break;
        }
        else if ((int)time(NULL) >= allPolls[i]->time + 30)
        {

          ui_display("POLL", "30 Seconds Have passed since the poll was intiated!");
          break;
        }
        else if (response > 0 && response <= allPolls[i]->optionsLength && allPolls[i]->options[response] != NULL)
        {
          char voteMsg[64];
          sprintf(voteMsg, "%s~%d~%d", RESPONSE_INDICATOR, pollidInt, response);

          allPolls[i]->hasVoted = true;

          char votedMsg[64];
          sprintf(votedMsg, "You voted for option %d!", response);
          ui_display("POLL", votedMsg);
          char *netVote = strdup(voteMsg);
          caesar_cipher(netVote, CIPHER_KEY);
          if (parent_socket != -1)
          {
            send_message(parent_socket, netVote);
          }

          for (int j = 0; j < numClients; j++)
            send_message(clientConnections[j], netVote);
        }
        else
        {
          ui_display("POLL", "Please try again with a valid response number");
        }
      }
    }

    if (!validId)
    {
      ui_display("POLL", "Please try again with a valid poll id");
    }
  }

  else
  {
    // Format the string to include the username
    char formattedString[32];
    sprintf(formattedString, "%s: %s", username, message);

    ui_display("CHAT", formattedString);

    char *netMsg = strdup(formattedString); //Copy message
    caesar_cipher(netMsg, CIPHER_KEY);  //Forgot the encryption here, thats what crashed during the presentation

    // Send Message to our parent connection
    if (parent_socket != -1)
    {
      int rc = send_message(parent_socket, netMsg);
      if (rc == -1)
      {
        perror("Failed to send message to server");
        exit(EXIT_FAILURE);
      }
    }

    // TODO: Send Message to child connections
    for (int i = 0; i < numClients; i++)
    {
      int rc = send_message(clientConnections[i], netMsg);
      if (rc == -1)
      {
        perror("Failed to send message to child");
        exit(EXIT_FAILURE);
      }
    }
    free(netMsg);
  }
}


//main
int main(int argc, char **argv)
{
  // Make sure the arguments include a username
  if (argc != 2 && argc != 4)
  {
    fprintf(stderr, "Usage: %s <username> [<peer> <port number>]\n", argv[0]);
    exit(1);
  }

  // Save the username in a global
  username = argv[1];
  pthread_t threads[2];

  // TODO: Set up a server socket to accept incoming connections
  unsigned short port = 0;
  server_socket_fd = server_socket_open(&port);
  if (server_socket_fd == -1)
  {
    perror("Server socket was not opened");
    exit(EXIT_FAILURE);
  }

  // Start listening for connections, with a maximum of one queued connection
  if (listen(server_socket_fd, 1))
  {
    perror("listen failed");
    exit(EXIT_FAILURE);
  }

  // Create thread to listen to parent peer
  if (pthread_create(&threads[0], NULL, peerListener, NULL))
  {
    perror("pthread_create failed");
    exit(2);
  }

  // Did the user specify a peer we should connect to?
  if (argc == 4)
  {
    // Unpack arguments
    char *peer_hostname = argv[2];
    unsigned short peer_port = atoi(argv[3]);
    // Connect to the server
    parent_socket = socket_connect(peer_hostname, peer_port);
    if (parent_socket == -1)
    {
      perror("Failed to connect");
      exit(EXIT_FAILURE);
    }
    // Create thread to listen to parent peer
    if (pthread_create(&threads[1], NULL, parentListener, NULL))
    {
      perror("pthread_create failed");
      exit(2);
    }
  }

  // Set up the user interface. The input_callback function will be called
  // each time the user hits enter to send a message.
  ui_init(input_callback);

  // Once the UI is running, you can use it to display log messages
  ui_display("INFO", "This is a handy log message.");
  char formattedString[25];
  sprintf(formattedString, "%d", port);
  ui_display("HOST", formattedString);
  // Run the UI loop. This function only returns once we call ui_stop() somewhere in the program.
  ui_run();
  close(server_socket_fd);

  return 0;
}
