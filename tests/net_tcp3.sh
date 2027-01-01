# TCP servers
# Scenari: the clients who wait, each direction ended alone, and a server which starts again
ERROR ON

NODE alice 1
IP4_CONFIG alice:eth:1 "ip=192.168.0.1 mask=255.255.255.0"
LINK lan alice:eth:1
NODE bob 1
IP4_CONFIG bob:eth:1 "ip=192.168.0.2 mask=255.255.255.0"
LINK lan bob:eth:1
TEMPO

# UDP has no connection
SOCKET alice @u udp
LISTEN_KO @u EOPNOTSUPP
SHUTDOWN_KO @u WR EOPNOTSUPP
CLOSE @u

# The handshake of these clients doesn't wait for accept()
SOCKET alice @srv tcp
BIND @srv 0.0.0.0:80
LISTEN @srv 1
LISTEN @srv 2
SOCKET bob @s tcp
SOCKET bob @s2 tcp
SOCKET bob @s3 tcp
CONNECT @s 192.168.0.1:80
CONNECT @s2 192.168.0.1:80
LISTEN @srv 3
CONNECT @s3 192.168.0.1:80
ACCEPT @srv @c 2000
ACCEPT @srv @c2 2000
ACCEPT @srv @c3 2000
ACCEPT_KO @srv EAGAIN

# The client has nothing more to send, but the server still responds
DATA @d 5000
DATA @r 1
SEND @s @d
SHUTDOWN @s WR
SHUTDOWN @s WR
WRITE_KO @s EPIPE
TEMPO
RECV @c @r
FILL @c @s
FINISHED @c
TEXT @d "Here is your response"
TEXT @r "-"
SEND @c @d
RECV @s @r
EXPECT EQ @d @r
RECV_KO @s EAGAIN
CLOSE @c
FINISHED @s
CLOSE @s

# Each side ends its own direction, then close() has nothing more to say
SHUTDOWN @c2 WR
FINISHED @s2
SHUTDOWN @s2 WR
FINISHED @c2
CLOSE @s2
CLOSE @c2

# Who doesn't read anymore isn't an obstacle for the other side
SEND @s3 @d
TEMPO
SHUTDOWN @c3 RD
FINISHED @c3
DATA @d 20000
SEND @s3 @d
SEND @s3 @d
SEND @s3 @d
SEND @s3 @d
TEMPO
FINISHED @c3
TEXT @d "Only one direction"
SEND @c3 @d
RECV @s3 @r
EXPECT EQ @d @r
SHUTDOWN @c3 RDWR
FINISHED @s3
CLOSE @c3
CLOSE @s3

# A server starts again: the previous connections still use its port
SOCKET bob @s tcp
CONNECT @s 192.168.0.1:80
ACCEPT @srv @c 2000
SOCKET alice @new tcp
REUSE @new
BIND_KO @new 0.0.0.0:80
CLOSE @srv
SOCKET alice @other tcp
BIND_KO @other 0.0.0.0:80
CLOSE @other
BIND @new 127.0.0.1:80
LISTEN @new 5
TEXT @d "Still there"
SEND @s @d
RECV @c @r
EXPECT EQ @d @r
SOCKET alice @s2 tcp
CONNECT @s2 127.0.0.1:80
ACCEPT @new @c2 2000
SEND @c2 @d
RECV @s2 @r
EXPECT EQ @d @r
CLOSE @c
FINISHED @s
CLOSE @s
CLOSE @s2
FINISHED @c2
CLOSE @c2
CLOSE @new

# Any port, and a socket which has failed to connect
SOCKET alice @srv tcp
CONNECT_KO @srv 192.168.0.2:80 ECONNREFUSED
LISTEN @srv 5
CLOSE @srv

RMBUF @d
RMBUF @r
UNLINK lan alice:eth:1
UNLINK lan bob:eth:1
KILL alice
KILL bob
QUIT
