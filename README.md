# Otto 2: a small talking robot you can build

![Otto 2](img/hero.jpg)

He listens, answers with a voice, makes faces and walks a little. His body is the free [Otto DIY](https://www.ottodiy.com) robot, his head is new, and an AI does the talking.

**Start here:** open the build guide, `index.html`. Download everything with **Code > Download ZIP**, unpack it and open the file in your browser. It has 56 steps with pictures.

| Folder | What is in it |
|---|---|
| `stl/` | parts to print |
| `code/1_power_test`, `2_center_motors`, `3_otto_robot` | programs for the robot (Arduino IDE, ESP32-S3) |
| `code/brain` | the program for your Windows computer: it hears him, thinks and answers |
| `img/` | the pictures of the guide |

## You need
A 3D printer, a soldering iron, a multimeter, a Windows computer and about 40 euros of parts, plus a few small ones. The full list is in the guide. The brain uses the Claude API: you need your own key, and it costs a little per conversation.

## Not tested by us yet
- The speaker mount in `head_C2.stl` is new. On our own robot the first version was too narrow. Print `speaker_test_piece.stl` first (40 minutes).
- Running on one cell with a fuse. Ours runs on two cells side by side.

## Safety
This is a hobby project for adults, not a toy. A lithium cell can burn: the battery is the last step, only after everything works from a bench supply. Wear eye protection when you cut and solder.

## Films
- [I Gave My Robot an AI Brain. He Lost a Race to One Without.](https://youtu.be/qDdm6Q2AM4Y)
- [More robots: Robot Trouble](https://www.youtube.com/@RobotTrouble)

## Licence
[CC BY-SA 4.0](https://creativecommons.org/licenses/by-sa/4.0/). `body.stl`, `leg.stl`, `foot_left.stl` and `foot_right.stl` are the unchanged Otto DIY parts, same licence. New or changed: head, face, cap, hair, shoes, trophy, electronics and programs. No warranty: you build it at your own risk. Not affiliated with Otto DIY or Anthropic.
