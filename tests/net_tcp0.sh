# TCP sockets
# Scenari: connections, messages, all the ways to end, and refused operations
ERROR ON

NODE alice 1
IP4_CONFIG alice:eth:1 "ip=192.168.0.1 mask=255.255.255.0"
LINK lan alice:eth:1
NODE bob 1
IP4_CONFIG bob:eth:1 "ip=192.168.0.2 mask=255.255.255.0"
LINK lan bob:eth:1
TEMPO

# A listening socket: the handshake doesn't need accept(), it only gives the client
SOCKET alice @srv tcp
BIND @srv 0.0.0.0:80
SOCKET bob @s tcp
# It doesn't listen yet, and nobody is on the other port
CONNECT_KO @s 192.168.0.1:80 ECONNREFUSED
CONNECT_KO @s 192.168.0.1:81 ECONNREFUSED
CONNECT_KO @s 192.168.0.77:80 EHOSTUNREACH
RECV_KO @s ENOTCONN
WRITE_KO @s ENOTCONN
SHUTDOWN_KO @s RDWR ENOTCONN
ACCEPT_KO @srv EINVAL
LISTEN @srv 5
ACCEPT_KO @srv EAGAIN
SHUTDOWN_KO @srv RDWR ENOTCONN
ACCEPT @srv @none 0
EXPECT NULL @none @none
CONNECT @s 192.168.0.1:80
CONNECT_KO @s 192.168.0.1:80 EISCONN
LISTEN_KO @s EINVAL
CONNECT_KO @srv 192.168.0.2:80 EINVAL
ACCEPT @srv @c 2000

# Messages on both directions
DATA @r 1
TEXT @d "Hello, I'm Bob"
RECV_KO @c EAGAIN
SEND @s @d
RECV @c @r
EXPECT EQ @d @r
TEXT @d "Hello Bob, I'm Alice"
SEND @c @d
RECV @s @r
EXPECT EQ @d @r
DATA @d 1460
SEND @c @d
RECVFROM @s @r 192.168.0.1:80
EXPECT EQ @d @r

# Two clients on the same port
SOCKET bob @s2 tcp
CONNECT @s2 192.168.0.1:80
ACCEPT @srv @c2 2000
DATA @d 33
SEND @s2 @d
RECV @c2 @r
EXPECT EQ @d @r
RECV_KO @c EAGAIN

# The client closes first, the last data are still there
SEND @s @d
CLOSE @s
RECV @c @r
EXPECT EQ @d @r
FINISHED @c
FINISHED @c
CLOSE @c

# The server closes first, its client might still send something but nobody reads it
CLOSE @c2
FINISHED @s2
SEND @s2 @d
TEMPO
RECV_KO @s2 ECONNRESET
WRITE_KO @s2 EPIPE
CLOSE @s2
CONNECTIONS alice 0

# Data never read: the other side must know it
SOCKET bob @s tcp
CONNECT @s 192.168.0.1:80
ACCEPT @srv @c 2000
SEND @s @d
TEMPO
CLOSE @c
TEMPO
RECV_KO @s ECONNRESET
CLOSE @s

# Clients nobody accepts
SOCKET bob @s tcp
CONNECT @s 192.168.0.1:80
SOCKET bob @s2 tcp
CONNECT @s2 192.168.0.1:80
CLOSE @srv
TEMPO
RECV_KO @s ECONNRESET
RECV_KO @s2 ECONNRESET
CLOSE @s
CLOSE @s2

# The port is free
SOCKET alice @srv tcp
BIND @srv 192.168.0.1:80
LISTEN @srv 5

# Loopback, and our own address
SOCKET alice @s tcp
CONNECT_KO @s 127.0.0.1:80 ECONNREFUSED
CONNECT @s 192.168.0.1:80
ACCEPT @srv @c 2000
SEND @s @d
RECV @c @r
EXPECT EQ @d @r
TRANSFER @s @c 300000
CLOSE @s
FINISHED @c
CLOSE @c

# Nobody reads: the sender has to wait
SOCKET bob @s tcp
CONNECT @s 192.168.0.1:80
ACCEPT @srv @c 2000
FILL @s @c
TRANSFER @s @c 100000
CLOSE @c
FINISHED @s
CLOSE @s
CLOSE @srv

RMBUF @d
RMBUF @r
# Some connections wait for late packets (TIME_WAIT), it's not a reason to stay
UNLINK lan alice:eth:1
UNLINK lan bob:eth:1
KILL alice
KILL bob
QUIT
