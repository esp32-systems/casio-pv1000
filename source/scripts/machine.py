#!/usr/bin/env python3
# *******************************************************************************************
# *******************************************************************************************
#
#       Name :      machine.py
#       Purpose :   What belongs to the PV-1000 in control.py.
#       Date :      27th December 2026
#       Author :    Paul Robson (paul@robsons.org.uk) and claude.ai
#
# *******************************************************************************************
# *******************************************************************************************
#
#       control.py is the same in every emulator. The settings, and what they do, are at its start.
#
# *******************************************************************************************
# *******************************************************************************************

from control import *

NAME = "the PV-1000"
GREETING = "PV1000CONTROL"
HAS = "try sound regs joy menu"
FRAME_RATE = 17897727 / 4 / (288 * 262)   # 59.30 frames a second
PARTS = [("Z80","the Z80"),("video","passing the lines on (the PC : drawing them)"),
         ("sound","counting the sound's time, and the interrupts"),
         ("frame","the joysticks, and the frame's own work"),("control","control.py's commands"),
         ("menu","the menu and the special keys"),("update","COMUpdate : USB and keyboard polling")]
REGISTERS = ["AF","BC","DE","HL","IX","IY","SP","PC","AF'","BC'","DE'","HL'","I","R","IM","IFF"]
FLAGS = ("AF","SZ5H3PNC")
JOYSTICK = { "up":0x01,"down":0x02,"left":0x04,"right":0x08,                    # JOY's bits
            "b1":0x10,"b2":0x20,"select":0x40,"start":0x80 }
JOYSTICK_WORD = "JOY"
START_DIRECTORY = "/software/casio-pv1000"

@Command("cart [name | -]","what cartridge is in, or change it","media",(0,1))
def Cart(link,storage,words,args):
    if words and words[0] != "?":                                               # (? once asked what is in.)
        link.Command("CART",*([] if words[0].lower() in ("-","none") else [ Name(words[0]) ]),timeout = 60)
    ShowIn("cartridge",Text(link.Command("GETCART")))

@Command("start <file>","put in a cartridge that is on the storage, and start it","media",(1,1))
def Start(link,storage,words,args):
    link.Command("CART",Name(words[0]),timeout = 60)

@Command("ports","the ASIC's registers $F8-$FF, the IRQ, the line and frame","memory")
def PortsCommand(link,storage,words,args):
    regs,irq,line,frame = link.Command("PORTS").split()
    regs = bytes.fromhex(regs)
    print("  ".join("${0:02X}={1:02X}".format(0xF8 + i,b) for i,b in enumerate(regs)))
    print("IRQ {0}  line {1}  frame {2}".format(irq,int(line,16),int(frame,16)))
