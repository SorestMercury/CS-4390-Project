
output:
	gcc -Wall -o peer1/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer2/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer3/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o tracker tracker.c

clean:
	rm -f peer1/peer peer2/peer peer3/peer tracker