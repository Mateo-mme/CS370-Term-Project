![Project Architecture](designArchitectureImage.png)

change: TRIG 10/s triggered only during PIR motion
  why: less sd card useage while idle
change: Interrupts kept, with polling as baseline
  why: interrupts utilize less of the CPU(1.1%) and didnt drop any edges, polling used 12.3% of CPU,
  dropped 2 of 1000 edges
change: camera/frames as child processes
  why: libcamera uses c++ for its api so use rpicam-vid in C to interface with it
change: investigations of a possible subject use both sensors
  why: both sensors need to receive input so that a stray echo/motion doesn't start a camera event
change: delete frames, keep video
  why: save space on SD card
