
START 64M 64M 6K

# Needs an i386 module (built with the kernel) on bootrd/
INCLUDE mm_dlib.sh

# Files which are broken
ELF_FUZZ bootrd/ata.ko 600

# Check everything have been released
QUIT

