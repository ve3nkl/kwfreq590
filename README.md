#Panadapter for Kenwood TS-590SG
Kenwood TS-590SG is a fantastic transceiver. Separate Rx antenna input, solid state switching for QSK, very good specs... the list goes on. One downside is that it was designed a while ago when spectrum/ waterfall displays were not very common. Making a panadapter for TS-590SG was on my project wish list since I purchased the radio. 

To make one you need an SDR and a computer. I already own LimeSDR USB as well as few Raspberry Pi boxes. The radio has a special connector which could be configured to connect a secondary receiver. Unlike an actual antenna it is protected from high power Tx signals. An SDR is connected as a secondary receiver, the spectrum can be displayed by running an appropriate software on Raspberry Pi computer. Sounds not very complicated so far.

![Panadapter Setup](IMG20261229115313-sme.jpg) 

There is one problem though, how do you turn to the frequency you see on the screen? The ideal solution would be to have a marker on the spectrum screen corresponding to the frequency set on the rig. If the marker is properly synced, rotating the rig's knob makes the marker move. 

I was using SDRAngel as an app running on Rpi4 and it has its own RigCtl server. If you run a standard RigCtl server to control the rig (ports needs to be different, of course) then you can sync both of them by using rigsync. It does work but there is a noticeable delay which is really annoying.

After some experiments I decided to write a C program to perform synching. It creates a separate secondary thread to eliminate any delays. The main thread connects to TS-590 CAT interface and tells the radio to send new frequency every time the frequency changes (the 'AI2;' command). Then it reads the frequency sent by the rig and updates an atomically accessible field with the most recent frequency value. The other thread polls this field every 2ms and if the value changed calculates a new frequency offset and sends it to SDRAngel using its internal JSON API (libcurl was very helpful for doing this). 

Here is an example of starting the program:
```
./kwfreq590 -d /dev/ttyUSB0 -b 14050000    
```
This specifies serial USB device for CAT control as /dev/ttyUSB0 and uses 14.050 MHz as a central frequency (should match frequency in the middle of the SDRAngel spectrum/waterfall display. The program intercepts Control-C signal and performs a proper clean up before terminating.

No delays anymore, the marker moves in sync with the rig's knob.

I guess, the next step would be to add some band switching logic.

To build the executable I was using the following command on Rpi4:
```
cc kwfreq590.c -o kwfreq590 -lcurl
``` 