#pragma once

// Create the listening socket (exits on failure).
int setup_tracker(int port);
// Accept clients and peer trackers forever; one thread per connection.
void tracker_loop(int server_fd);
