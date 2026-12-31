# UDP sockets
# Scenari: messages of all sizes, addresses of the senders and refused operations
ERROR ON

NODE alice 1
IP4_CONFIG alice:eth:1 "ip=192.168.0.1 mask=255.255.255.0"
LINK lan alice:eth:1
NODE bob 1
IP4_CONFIG bob:eth:1 "ip=192.168.0.2 mask=255.255.255.0"
LINK lan bob:eth:1
TEMPO

SOCKET alice @a udp
BIND @a 192.168.0.1:7003
# This port is used, and this address isn't ours
SOCKET alice @b udp
BIND_KO @b 0.0.0.0:7003
BIND_KO @b 192.168.0.9:7004
# Port 0 selects any port
BIND @b 0.0.0.0:0
SOCKET alice @c udp
BIND @c 0.0.0.0:0

SOCKET bob @s udp
BIND @s 0.0.0.0:4000

# The sizes might be odd, and one byte might be received for nothing
DATA @r 1
DATA @d 1
SENDTO @s 192.168.0.1:7003 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 17
SENDTO @s 192.168.0.1:7003 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 777
SENDTO @a 192.168.0.2:4000 @d
RECVFROM @s @r 192.168.0.1:7003
EXPECT EQ @d @r
DATA @d 0
SENDTO @a 192.168.0.2:4000 @d
RECVFROM @s @r 192.168.0.1:7003
EXPECT EQ @d @r

# The biggest one, and one more byte
DATA @d 1472
SENDTO @s 192.168.0.1:7003 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
SOCKET bob @t udp
CONNECT @t 192.168.0.1:7003
DATA @d 65507
SENDTO @s 192.168.0.1:7003 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 65508
SEND_KO @t @d

# A port is given to the sockets which have none
DATA @d 100
SEND @t @d
RECVFROM @a @r 192.168.0.2
EXPECT EQ @d @r

# A connected socket doesn't listen to the others
SOCKET alice @e udp
BIND @e 0.0.0.0:7010
CONNECT @e 192.168.0.2:4001
SENDTO @s 192.168.0.1:7010 @d
SOCKET bob @u udp
BIND @u 0.0.0.0:4001
DATA @d 33
SENDTO @u 192.168.0.1:7010 @d
RECVFROM @e @r 192.168.0.2:4001
EXPECT EQ @d @r

# Loopback, and our own address
SENDTO @s 127.0.0.1:4001 @d
RECVFROM @u @r 127.0.0.1:4000
EXPECT EQ @d @r
SENDTO @s 192.168.0.2:4001 @d
RECVFROM @u @r 192.168.0.2:4000
EXPECT EQ @d @r

# Everybody on the network
DATA @d 45
SOCKET bob @v udp
BIND @v 0.0.0.0:9
SENDTO @c 192.168.0.255:9 @d
RECVFROM @v @r 192.168.0.1
EXPECT EQ @d @r

# Nobody has this address
SOCKET alice @f udp
CONNECT @f 192.168.0.77:9
SEND_KO @f @d
# and there is no gateway
SOCKET alice @g udp
CONNECT @g 10.1.2.3:9
SEND_KO @g @d

# The first packets might be lost, the hardware address is asked again
UNLINK lan alice:eth:1
LINK lan alice:eth:1
TEMPO
LOSE 1
SENDTO @a 192.168.0.2:4000 @d
RECVFROM @s @r 192.168.0.1:7003
EXPECT EQ @d @r

# A port can be used again
CLOSE @a
BIND_KO @b 0.0.0.0:7003
SOCKET alice @a udp
BIND @a 0.0.0.0:7003

CLOSE @a
CLOSE @b
CLOSE @c
CLOSE @e
CLOSE @f
CLOSE @g
CLOSE @s
CLOSE @t
CLOSE @u
CLOSE @v
UNLINK lan alice:eth:1
UNLINK lan bob:eth:1
KILL alice
KILL bob
RMBUF @d
RMBUF @r
QUIT
