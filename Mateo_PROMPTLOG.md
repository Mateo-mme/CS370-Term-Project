# Mateo Estrada prompt log
## Episodes
### 1.HW-Soak attempt 1(hardware debug):
  ```sh
  prompt: tools/soak.sh status + val20
  response: every reading about 30 cm away, 0 investigations, stopped after 243 s with shutdown
  outcome: new attempt made, readings set to 18 cm away
  ```
### 2.process liveness test failure (revised):
  ```sh
  trigger:failed checks and printed heartbeat with proc_pir=down pid_pir=33956
  response/outcome: restarted process that hasn't sent hello yet reads down but already has a pid, change state to starting
  if heartbeat in 15 ms before hello
  ```
### 3.48 hr soak plan (plan):
  ```sh
 prompt: ~describe what is required of soak
  response/outcome: plan table of what to implement -> track liveness in heartbeat, account for ECHO
  unplug, track duration, track cpu + rss
  ```
### 4.single frame background mask/isolation (rejected):
  ```sh
 claude proposal: use otsu model to mask background
  response from user: would knn be an alternative to account for texture and lighting where
  otsu struggles, also use more then one frame to handle moving textures
  response/outcome: tested knn sauvola and otsu in hw-fe-1 to measure accurancy, evnetually settled on
  sauvola
  ```
### 5.camera plan paused for hardware checks (plan):
  ```sh
 prompt: before implementing phase 7,determine which camera utilities are installed and which
commands are appropriate for my os version
response: libcamera/rpicam  not installed, compatible with trixie 64bit OS, directions install libraries
  ```
### 6. interrupt friven input(plan):
  ```sh
 prompt: prompt for milestone 1
response: system must use interrupt driven input and compare against polling,
measuring event latency distributions and CPU utilization, install libpiod-dev
  ```

