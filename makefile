
output:
	mkdir -p peer1/cache peer1/media 
	mkdir -p peer2/cache peer2/media
	mkdir -p peer3/cache peer3/media
	mkdir -p peer4/cache peer4/media
	mkdir -p peer5/cache peer5/media
	mkdir -p peer6/cache peer6/media
	mkdir -p peer7/cache peer7/media
	mkdir -p peer8/cache peer8/media
	mkdir -p peer9/cache peer9/media
	mkdir -p peer10/cache peer10/media
	mkdir -p peer11/cache peer11/media
	mkdir -p peer12/cache peer12/media
	mkdir -p peer13/cache peer13/media

	gcc -Wall -o peer1/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer2/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer3/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer4/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer5/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer6/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer7/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer8/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer9/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer10/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer11/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer12/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o peer13/peer peer.c host.c port.c fetch.c util.c
	gcc -Wall -o tracker tracker.c

	echo "This is a test file for peers" > peer1/media/test.txt
	echo "This is a second test file for peers" > peer2/media/test2.txt

clean:
	rm -rf peer1 peer2 peer3 peer4 peer5 peer6 peer7 peer8 peer9 peer10 peer11 peer12 peer13
	rm -f tracker
