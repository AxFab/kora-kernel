
ERROR ON
# ----------------------------------------------------------------------------
# Create and execute tasks
START kloader.1
START kloader.2
TICK 5 1
START net_demon
TICK 2 2
SPAWN launcher
TICK 3 3
SPAWN job5
TICK 0 5
WAIT @w5
TICK 3 2
STOP
SHOW 0
TICK 0 1
WAIT @w1
TICK 0 3
WAIT @w3
TICK 0 4
WAIT @w4
SHOW 0


# Wake up everybody
AWAKE @w1
AWAKE @w3
AWAKE @w4
AWAKE @w5
SHOW 0
TICK 1
SHOW 0

# ----------------------------------------------------------------------------
# Ended tasks, the parent collects its children
REAPER 1
TICK 0 3
STOP 33
TICK 0 1
COLLECT 3 33
# The parent of job5 has ended, so it belongs to the reaper now
SHOW 0
TICK 0 5
STOP 55
TICK 0 1
COLLECT 5 55
SHOW 0

# ----------------------------------------------------------------------------
# Tasks on pause

# ----------------------------------------------------------------------------
# Threads

# ----------------------------------------------------------------------------
# Forks (later)

# ----------------------------------------------------------------------------
# Signals

# ----------------------------------------------------------------------------
# Exceptions and IRQ

# ----------------------------------------------------------------------------
# Keep track of CPU time

# ----------------------------------------------------------------------------
# Ressources

# ----------------------------------------------------------------------------
# System time
# A timer, with its delay, its interval, the ticks to do, and the messages expected
ITIMER 50 0 5 0
# The previous one also ends during this time
ITIMER 50 0 20 2
ITIMER 0 0 20 0
# Once each 40 ms, this one never stops
ITIMER 0 40 20 4

# ----------------------------------------------------------------------------
# Adjust time

# ----------------------------------------------------------------------------
# Balanced trees, used everywhere on the kernel
BBTREE 60
