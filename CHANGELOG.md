# Changes

"In the car" means a 2020 Chevrolet Bolt EV, if no other is named.

## Pi Zero W and Zero 2 W

### 1.5.2

- Repeat in cars that only know on and off, such as a 2012 Chevrolet Cruze: all
  three modes of the phone can be reached, and connecting no longer changes the
  phone to "repeat all".

### 1.5.1

- Always gives the answer about chapters that the car accepted. 1.5.0 kept trying
  others, and could lose the titles on a longer drive.

### 1.5.0

- The car shows title, artist and album: it wants an answer to every kind of
  detail it asks for, chapters included.
- The volume of the phone is ignored. BlueZ 5.79 needs a patch for that.
- The list on the screen starts with the current song, which is the row the car
  marks.

### 1.4.0

- The car sees a list of three songs instead of 1000, which took 20 s to load and
  blocked the buttons meanwhile. Picking a row does what it says.
- Quick presses of play/pause, and position display after an attempt to jump.

### 1.3.0

- Pairing without a PIN while no phone is connected, refused while one is.

### 1.2.0

- No more dropouts: 500 ms in reserve, real time priority, and a patch for
  bluealsa-aplay.
- Answers the way newer cars ask for titles (`GetPBTrackInfo`).

### 1.1.0

- The car recognises the iPod: high speed USB, and descriptors and answers copied
  from a genuine iPod classic. Tries five kinds of iPod in turn.
- Logs everything, on a drive of its own.

### 1.0.0

- First version. Not recognised by the car.

## Pico W

### 0.1.1

- Repeat in cars that only know on and off, as in 1.5.2.
- The log is written while music plays, too. Before, everything since the last pause
  was lost when the car switched the power off. Writing does not disturb the
  sound: 200 times within 150 s of music, no packet came late.
- Does not ask a phone to pair again that has removed the Pico from its list.
- The log tells the repeat and shuffle mode of the phone, and lasts longer.

### 0.1.0

- First version, works in the car.
