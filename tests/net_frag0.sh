# IPv4 fragments
# Scenari: big messages, with fragments which are lost, sent twice or in another order
ERROR ON

NODE alice 1
IP4_CONFIG alice:eth:1 "ip=192.168.0.1 mask=255.255.255.0"
LINK lan alice:eth:1
NODE bob 1
IP4_CONFIG bob:eth:1 "ip=192.168.0.2 mask=255.255.255.0"
LINK lan bob:eth:1
TEMPO

SOCKET alice @a udp
BIND @a 0.0.0.0:7000
SOCKET bob @b udp
BIND @b 0.0.0.0:4000
DATA @r 1

# Around the limits: 1472 bytes on a single packet, then 1480 for each fragment
DATA @d 1473
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 1479
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 1480
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 2951
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 2952
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 2953
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 2954
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 10001
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 65506
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
DATA @d 65507
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r

# All on the same computer
DATA @d 40000
SENDTO @b 127.0.0.1:4000 @d
RECVFROM @b @r 127.0.0.1:4000
EXPECT EQ @d @r

# Everybody on the network
SENDTO @b 192.168.0.255:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r

# In another order, and some of them twice
DATA @d 30000
SHUFFLE 21 0
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r
SHUFFLE 21 15
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r

# Two messages at the same time
DATA @e 5000
DATA @f 5000
SENDTO @a 192.168.0.2:4000 @e
RECVFROM @b @r 192.168.0.1:7000
EXPECT EQ @e @r
SHUFFLE 8 6
SENDTO @b 192.168.0.1:7000 @e
SENDTO @a 192.168.0.2:4000 @f
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @e @r
RECVFROM @b @r 192.168.0.1:7000
EXPECT EQ @f @r

# Without one of them, the message is never given. The next one isn't touched
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
NOTHING @a
SENDTO @b 192.168.0.1:7000 @e
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @e @r

# Many incomplete messages, the oldest ones are forgotten
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
LOSE 1
SENDTO @b 192.168.0.1:7000 @d
NOTHING @a
SENDTO @b 192.168.0.1:7000 @d
RECVFROM @a @r 192.168.0.2:4000
EXPECT EQ @d @r

# Pings also have fragments
PING alice 192.168.0.2 1472
PING alice 192.168.0.2 1473
SHUFFLE 7 3
PING bob 192.168.0.1 10000
PING alice 192.168.0.2 65507
PING alice 127.0.0.1 9000

# Damaged fragments
SENDTO @b 192.168.0.1:7000 @e
PING alice 192.168.0.2 20000
FUZZ lan 2000 3
FUZZ lan 2000 4
WAIT 500

CLOSE @a
SOCKET alice @c udp
BIND @c 0.0.0.0:7001
SENDTO @b 192.168.0.1:7001 @d
RECVFROM @c @r 192.168.0.2:4000
EXPECT EQ @d @r

CLOSE @b
CLOSE @c
# Those are never complete, the stack forgets them at the end
UNLINK lan alice:eth:1
UNLINK lan bob:eth:1
KILL alice
KILL bob
RMBUF @d
RMBUF @e
RMBUF @f
RMBUF @r
QUIT
