/* Xvfb test helper. The target is the test editor on a private display. */
#include <stdlib.h>
#include <X11/Xlib.h>

int main(int argc, char **argv)
{
	Display *d = XOpenDisplay(NULL);
	if (!d || argc != 2)
		return 1;
	Window w = strtoul(argv[1], NULL, 0);
	XEvent event = {0};
	event.xclient.type = ClientMessage;
	event.xclient.window = w;
	event.xclient.format = 32;
	event.xclient.message_type = XInternAtom(d, "WM_PROTOCOLS", False);
	event.xclient.data.l[0] = XInternAtom(d, "WM_DELETE_WINDOW", False);
	event.xclient.data.l[1] = CurrentTime;
	int success = XSendEvent(d, w, False, NoEventMask, &event);
	XCloseDisplay(d);
	return !success;
}
