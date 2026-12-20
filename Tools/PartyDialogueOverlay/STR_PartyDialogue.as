// STR_PartyDialogue.swf: the party's layer over the dialogue menu (DialogueMenu.swf), on the leader's game and in the
// members' party dialogue menu alike. PartyDialogueService loads it into _root.DialogueMenu_mc.STR_Party and calls
// STR_Update (who is on and who confirmed which option) and STR_Play (the menu's side of playing the option the party
// settled on: the click animation; the game plays the topic itself). It reports to the game through the menu's
// TopicClicked callback with a second argument, which the game's handler ignores (it takes exactly one): the option
// this player is on ("STR_Hover"), whether they went idle ("STR_Idle"), and log lines ("STR_Log:...").
//
// What it shows:
// - each player's name next to the option they're on, white; grey after a while without moving; gold, with a sweep of
//   light, once they confirm (click) it. Clicking the confirmed option again takes the vote back. The leader's name
//   has a crown. When an option's names don't fit before the screen's edge, the gaps shrink, then the names are
//   shortened (to 5 letters at least), then the last ones fold into "+N" (gold if one of them confirmed). The leader,
//   this player and confirmed votes are the last to fold.
// - the pick in gold with the same sweep, the rest dimmed and the names on the other options fading, before it plays
// - a small mark before options whose line moves a quest along
// - under the subtitle while a line plays: "Skip", the button's icon and how many asked, as in "Skip (M1) 1/3"
//
// Build: Tools/PartyDialogueOverlay/build.sh (FFDec compiles this into frame 1).

var self = this;
var menu = _root.DialogueMenu_mc;
var list = menu.TopicList;

var TOPIC_LIST_SHOWN = 1; // DialogueMenu.eMenuState
var TOPIC_CLICKED = 2;
var SHOW_GREETING = 0;

var WHITE = 0xF2EEE6;
var GREY = 0x77736C;
var GOLD = 0xD9B55E;
var DIM = 0x4A4A4A;
var QUEST_MARK = 0xCFC6A8;
var IDLE_MS = 5000;
var NAME_FONT = "$EverywhereFont";

var voteMode = false;     // two or more options and players: a click is a vote, the list stays up
var picked = -1;          // topic index the vote picked, shown in gold until it plays
var players = [];         // {name, hover, vote, idle, leader, self}, in the party's order
var skipIconName;        // the skip button's icon now shown, see SkipIcon
var skips = [];           // who asked to skip the line (only counted)
var quest = {};           // topic index -> true for options that move a quest along
var tags = [];            // a name clip per player
var mores = [];           // "+N" clips, one per option whose names don't all fit
var widths = {};          // name text -> its width in the tags' font, see Measure
var lastHover = -2;
var lastMouseX = 0;
var lastMouseY = 0;
var lastActive = getTimer();
var localIdle = false;
var lastFrame = getTimer();
var pickSheen = undefined;

function Report(aNumber, aTag)
{
   gfx.io.GameDelegate.call("TopicClicked",[aNumber,aTag]);
}

// "M|voting|picked", "P|name|hover|vote|idle|leader|self" per player, "S|name" per skip, "Q|topic" per quest option.
function STR_Update(aState)
{
   var lines = String(aState).split("\n");
   var head = lines[0].split("|");
   voteMode = head[1] == "1";
   var newPicked = Number(head[2]);
   players = [];
   skips = [];
   quest = {};
   var i = 1;
   while(i < lines.length)
   {
      var f = lines[i].split("|");
      if(f[0] == "P")
      {
         players.push({name:f[1],hover:Number(f[2]),vote:Number(f[3]),idle:f[4] == "1",leader:f[5] == "1",self:f[6] == "1"});
      }
      else if(f[0] == "S")
      {
         skips.push(f[1]);
      }
      else if(f[0] == "Q")
      {
         quest[f[1]] = true;
      }
      i++;
   }
   if(newPicked != picked)
   {
      if(newPicked >= 0 && menu.eMenuState == TOPIC_LIST_SHOWN)
      {
         list.SetSelectedTopic(newPicked);
         StartPickSheen(newPicked);
      }
      else if(picked >= 0)
      {
         list.UpdateList();
      }
      picked = newPicked;
   }
   HookClicks();
   UpdateSkips();
   return true;
}

// What DialogueMenu.onSelectionClick does to the menu, without its TopicClicked call: the game plays the topic itself.
// Only on a list still up (a player's own click already did this).
function STR_Play(aTopicIndex)
{
   picked = -1;
   voteMode = false;
   if(menu.eMenuState != TOPIC_LIST_SHOWN)
   {
      return false;
   }
   list.SetSelectedTopic(aTopicIndex);
   if(list.selectedEntry.topicIndex != aTopicIndex)
   {
      return false;
   }
   menu.eMenuState = TOPIC_CLICKED;
   var holder = menu.TopicListHolder;
   holder.gotoAndPlay("topicClicked");
   holder.TextCopy_mc._visible = true;
   holder.TextCopy_mc.textField.SetText(list.selectedEntry.text);
   // As the menu's own onSelectionClick places the copy; a list without that entry clip keeps it where it is.
   if(list.Entry4 != undefined)
   {
      var offset = holder.TextCopy_mc._y - list._y - list.Entry4._y;
      holder.TextCopy_mc.textField._y = 6.25 - offset;
   }
   return true;
}

// A vote doesn't play the clicked option's animation: the list stays up with the names, and another click changes or
// takes back the vote.
function HookClicks()
{
   if(menu.STR_OriginalSelectionClick != undefined)
   {
      return undefined;
   }
   menu.STR_OriginalSelectionClick = menu.onSelectionClick;
   menu.onSelectionClick = function()
   {
      self.Active();
      if(self.picked >= 0)
      {
         // The pick shows: nothing to click until it plays.
         return undefined;
      }
      if(self.voteMode && this.eMenuState == self.TOPIC_LIST_SHOWN && this.TopicList.selectedEntry != undefined)
      {
         gfx.io.GameDelegate.call("TopicClicked",[this.TopicList.selectedEntry.topicIndex]);
         // onItemSelect clears bAllowProgress after this; the timer sets it again, so another click changes the vote.
         this.StartProgressTimer();
      }
      else
      {
         // Some menus pass the click along (Veldun's: whether it was the mouse).
         this.STR_OriginalSelectionClick.apply(this,arguments);
      }
   };
}

function Active()
{
   lastActive = getTimer();
   if(localIdle)
   {
      localIdle = false;
      Report(0,"STR_Idle");
   }
}

function NameFormat(aSize)
{
   var fmt = new TextFormat();
   fmt.font = NAME_FONT;
   fmt.size = aSize;
   fmt.align = "left";
   return fmt;
}

function OptionSize()
{
   var e = list.GetClipByIndex(0);
   var size = e != undefined && e.textField != undefined ? e.textField.getTextFormat().size : undefined;
   return size > 0 ? size : 22;
}

function MakeText(aClip, aName, aDepth, aSize)
{
   aClip.createTextField(aName,aDepth,0,0,10,10);
   var tf = aClip[aName];
   tf.setNewTextFormat(NameFormat(aSize));
   tf.embedFonts = true;
   tf.selectable = false;
   tf.multiline = false;
   tf.wordWrap = false;
   tf.autoSize = "left";
   return tf;
}

// STR's leader crown (skyrim_ui assets/images/group/crown.svg, a 26x26 box), as the party widget and the name tags
// (NameTagService's DrawPartyCrown) show it: three balls, the points, and the band underneath.
function Crown(aClip)
{
   Ball(aClip,13,4,2);
   Ball(aClip,2,9,2);
   Ball(aClip,24,9,2);
   aClip.beginFill(0xFFFFFF,100);
   aClip.moveTo(12.09,5.78);
   aClip.lineTo(8,14);
   aClip.lineTo(3.53,10.28);
   aClip.lineTo(2.41,10.97);
   aClip.lineTo(4.09,19);
   aClip.lineTo(21.91,19);
   aClip.lineTo(23.59,10.97);
   aClip.lineTo(22.47,10.28);
   aClip.lineTo(18,14);
   aClip.lineTo(13.91,5.78);
   aClip.lineTo(12.09,5.78);
   aClip.endFill();
   aClip.beginFill(0xFFFFFF,100);
   aClip.moveTo(4,21);
   aClip.lineTo(22,21);
   aClip.lineTo(22,22.5);
   aClip.curveTo(22,24,20.5,24);
   aClip.lineTo(5.5,24);
   aClip.curveTo(4,24,4,22.5);
   aClip.lineTo(4,21);
   aClip.endFill();
}

function Ball(aClip, aX, aY, aRadius)
{
   var c = aRadius / Math.cos(Math.PI / 8);
   aClip.beginFill(0xFFFFFF,100);
   aClip.moveTo(aX + aRadius,aY);
   var i = 1;
   while(i <= 8)
   {
      var a = i * Math.PI / 4;
      var mid = a - Math.PI / 8;
      aClip.curveTo(aX + Math.cos(mid) * c,aY + Math.sin(mid) * c,aX + Math.cos(a) * aRadius,aY + Math.sin(a) * aRadius);
      i++;
   }
   aClip.endFill();
}

// A soft band of light, moved across its mask from left to right.
function MakeSheen(aParent, aDepth, aWidth, aHeight)
{
   var holder = aParent.createEmptyMovieClip("STR_Sheen" + aDepth,aDepth);
   var band = holder.createEmptyMovieClip("band",1);
   var w = Math.max(aHeight,18);
   band.beginGradientFill("linear",[0xFFFFFF,0xFFF6D8,0xFFFFFF],[0,85,0],[0,128,255],{matrixType:"box",x:0,y:0,w:w,h:aHeight,r:0});
   band.moveTo(0,0);
   band.lineTo(w,0);
   band.lineTo(w,aHeight);
   band.lineTo(0,aHeight);
   band.lineTo(0,0);
   band.endFill();
   band.blendMode = "add";
   var mask = holder.createEmptyMovieClip("mask",2);
   mask.beginFill(0,100);
   mask.moveTo(0,0);
   mask.lineTo(aWidth,0);
   mask.lineTo(aWidth,aHeight);
   mask.lineTo(0,aHeight);
   mask.lineTo(0,0);
   mask.endFill();
   band.setMask(mask);
   holder.bandWidth = w;
   holder.width = aWidth;
   holder.start = getTimer();
   holder.duration = 550;
   band._x = - w;
   return holder;
}

// True while it's still moving.
function StepSheen(aSheen)
{
   if(aSheen == undefined)
   {
      return false;
   }
   var t = (getTimer() - aSheen.start) / aSheen.duration;
   if(t >= 1)
   {
      aSheen.removeMovieClip();
      return false;
   }
   aSheen.band._x = - aSheen.bandWidth + t * (aSheen.width + aSheen.bandWidth);
   return true;
}

function MakeTag(aIndex)
{
   var tag = self.createEmptyMovieClip("STR_Tag" + aIndex,100 + aIndex);
   tag.crown = tag.createEmptyMovieClip("crown",1);
   Crown(tag.crown);
   tag.crownColor = new Color(tag.crown);
   // As the name tags size it: 0.8 of the font size, a quarter of it before the name.
   var fontSize = Math.round(OptionSize() * 0.72);
   tag.crownSize = fontSize * 0.8;
   tag.crownGap = fontSize * 0.25;
   tag.crown._xscale = tag.crownSize / 26 * 100;
   tag.crown._yscale = tag.crown._xscale;
   tag.tf = MakeText(tag,"tf",2,Math.round(OptionSize() * 0.72));
   // The colour is only written while it fades, so a new tag gets its first one here; the format has none (black).
   tag.color = WHITE;
   tag.tf.textColor = WHITE;
   tag.crownColor.setRGB(WHITE);
   tag.shownVote = -1;
   tag._alpha = 0;
   tag.fade = 0;
   return tag;
}

// The largest difference between two colours' channels.
function ColorDistance(aFrom, aTo)
{
   var r = Math.abs((aFrom >> 16 & 0xFF) - (aTo >> 16 & 0xFF));
   var g = Math.abs((aFrom >> 8 & 0xFF) - (aTo >> 8 & 0xFF));
   var b = Math.abs((aFrom & 0xFF) - (aTo & 0xFF));
   return Math.max(r,Math.max(g,b));
}

function Mix(aFrom, aTo, aT)
{
   var r1 = aFrom >> 16 & 0xFF;
   var g1 = aFrom >> 8 & 0xFF;
   var b1 = aFrom & 0xFF;
   var r = Math.round(r1 + ((aTo >> 16 & 0xFF) - r1) * aT);
   var g = Math.round(g1 + ((aTo >> 8 & 0xFF) - g1) * aT);
   var b = Math.round(b1 + ((aTo & 0xFF) - b1) * aT);
   return r << 16 | g << 8 | b;
}

function TextLeft(aField)
{
   var align = aField.getTextFormat().align;
   if(align == "center")
   {
      return aField._x + (aField._width - aField.textWidth) / 2;
   }
   if(align == "right")
   {
      return aField._x + aField._width - aField.textWidth - 2;
   }
   return aField._x + 2;
}

function FirstLineHeight(aField)
{
   var n = aField.numLines != undefined ? aField.numLines : aField.bottomScroll;
   if(!(n > 0))
   {
      n = 1;
   }
   return aField.textHeight / n;
}

// The visible entry clip showing a topic, or undefined.
function EntryFor(aTopicIndex)
{
   var i = 0;
   while(i < list.iMaxItemsShown)
   {
      var e = list.GetClipByIndex(i);
      if(e != undefined && e._visible && e.itemIndex != undefined && list.EntriesA[e.itemIndex].topicIndex == aTopicIndex)
      {
         return e;
      }
      i++;
   }
   return undefined;
}

function Diamond(aClip, aX, aY, aRadius, aColor)
{
   aClip.beginFill(aColor,85);
   aClip.moveTo(aX,aY - aRadius);
   aClip.lineTo(aX + aRadius,aY);
   aClip.lineTo(aX,aY + aRadius);
   aClip.lineTo(aX - aRadius,aY);
   aClip.lineTo(aX,aY - aRadius);
   aClip.endFill();
}

function DrawEntries()
{
   var i = 0;
   while(i < list.iMaxItemsShown)
   {
      var e = list.GetClipByIndex(i);
      if(e != undefined && e.textField != undefined)
      {
         if(e.STR_Mark == undefined)
         {
            e.createEmptyMovieClip("STR_Mark",16002);
         }
         var tf = e.textField;
         var entry = e._visible && e.itemIndex != undefined ? list.EntriesA[e.itemIndex] : undefined;
         e.STR_Mark.clear();
         if(entry != undefined && quest[String(entry.topicIndex)])
         {
            Diamond(e.STR_Mark,TextLeft(tf) - 14,tf._y + 2 + FirstLineHeight(tf) / 2,4,QUEST_MARK);
         }
         if(picked >= 0 && entry != undefined)
         {
            tf.textColor = entry.topicIndex == picked ? GOLD : DIM;
         }
      }
      i++;
   }
}

function StartPickSheen(aTopicIndex)
{
   var e = EntryFor(aTopicIndex);
   if(e == undefined)
   {
      return undefined;
   }
   var tf = e.textField;
   var pt = {x:TextLeft(tf),y:tf._y};
   e.localToGlobal(pt);
   self.globalToLocal(pt);
   if(pickSheen != undefined)
   {
      pickSheen.removeMovieClip();
   }
   pickSheen = MakeSheen(self,90,tf.textWidth + 4,tf.textHeight + 4);
   pickSheen._x = pt.x;
   pickSheen._y = pt.y;
   pickSheen.duration = 600;
}

// The button that skips a line (a click on PC, the confirm button on a gamepad, see DialogueMenu.onItemSelect).
function IsGamepad()
{
   var platform = menu.ExitButton.CurrentPlatform;
   return platform != undefined && platform != 0;
}

function FillCircle(aClip, aRadius, aColour)
{
   var k = Math.tan(Math.PI / 8);
   aClip.beginFill(aColour,100);
   aClip.moveTo(aRadius,0);
   var i = 1;
   while(i <= 8)
   {
      var a = i * Math.PI / 4;
      var mid = a - Math.PI / 8;
      var c = aRadius / Math.cos(Math.PI / 8);
      aClip.curveTo(Math.cos(mid) * c,Math.sin(mid) * c,Math.cos(a) * aRadius,Math.sin(a) * aRadius);
      i++;
   }
   aClip.endFill();
}

function FillRoundSquare(aClip, aHalf, aCorner, aColour)
{
   var h = aHalf;
   var c = aCorner;
   aClip.beginFill(aColour,100);
   aClip.moveTo(- h + c,- h);
   aClip.lineTo(h - c,- h);
   aClip.curveTo(h,- h,h,- h + c);
   aClip.lineTo(h,h - c);
   aClip.curveTo(h,h,h - c,h);
   aClip.lineTo(- h + c,h);
   aClip.curveTo(- h,h,- h,h - c);
   aClip.lineTo(- h,- h + c);
   aClip.curveTo(- h,- h,- h + c,- h);
   aClip.endFill();
}

// A button in the style of the game's own button art (Interface/startmenu.swf's 360_A, the dialogue menu's Mouse1): a
// dark face in a grey ring, the label in light grey. For the buttons the dialogue menu has no art for.
function DrawButton(aClip, aLabel, aRound)
{
   var shape = aClip.createEmptyMovieClip("shape",1);
   if(aRound)
   {
      FillCircle(shape,31,0x55504C);
      FillCircle(shape,27,0x8A8580);
      FillCircle(shape,23,0x4A4542);
   }
   else
   {
      FillRoundSquare(shape,31,12,0x55504C);
      FillRoundSquare(shape,27,9,0x8A8580);
      FillRoundSquare(shape,23,7,0x4A4542);
   }
   var fmt = new TextFormat();
   fmt.font = NAME_FONT;
   fmt.size = aLabel.length > 1 ? 30 : 36;
   fmt.align = "center";
   aClip.createTextField("label",2,-40,-30,80,60);
   var tf = aClip.label;
   tf.setNewTextFormat(fmt);
   tf.embedFonts = true;
   tf.selectable = false;
   tf.autoSize = "center";
   tf.text = aLabel;
   tf.textColor = 0xD6D2CC;
   tf._x = - tf._width / 2;
   tf._y = - tf._height / 2;
}

// The skip button's icon: the dialogue menu's own art when it has it (attached to the menu, as attachMovie looks in the
// library of the movie a clip belongs to: Enderal's and the vanilla menu have Mouse1 and PS3_A), otherwise drawn here
// (Xbox's A, which no dialogue menu has, and Mouse1 in menus without it, such as Veldun's).
function SkipIcon()
{
   var platform = menu.ExitButton.CurrentPlatform;
   var name = !IsGamepad() ? "Mouse1" : (platform == 3 || platform == 5 ? "PS3_A" : "360_A");
   if(skipIconName == name)
   {
      return self.skipIcon;
   }
   skipIconName = name;
   self.skipIcon.removeMovieClip();
   menu.STR_SkipIcon.removeMovieClip();

   var holder = menu.createEmptyMovieClip("STR_SkipIcon",menu.getNextHighestDepth());
   if(holder.attachMovie(name,"art",1) != undefined)
   {
      self.skipIcon = holder;
      return holder;
   }
   holder.removeMovieClip();

   var drawn = self.createEmptyMovieClip("skipDrawn",82);
   if(name == "Mouse1")
   {
      DrawButton(drawn,"M1",false);
   }
   else if(name == "360_A")
   {
      DrawButton(drawn,"A",true);
   }
   else
   {
      DrawButton(drawn,"X",true);
   }
   self.skipIcon = drawn;
   return drawn;
}

// Places an icon with its box at (aX, aY) in this movie's space, wherever the clip lives.
function PlaceIcon(aIcon, aX, aY)
{
   var pt = {x:aX,y:aY};
   self.localToGlobal(pt);
   aIcon._parent.globalToLocal(pt);
   var bounds = aIcon.getBounds(aIcon);
   aIcon._x = pt.x - bounds.xMin * aIcon._xscale / 100;
   aIcon._y = pt.y - bounds.yMin * aIcon._yscale / 100;
}

// While a line plays with two players or more: "Skip", the button's icon and how many asked ("1/3"), the icon on the
// subtitle's centre line. Only the count changes colour (gold once someone asked), so it's what the eye catches. Run
// every frame, as a line starting or ending isn't a state update; it only redraws on a change.
function UpdateSkips()
{
   var sub = menu.SubtitleText;
   var lineUp = (menu.eMenuState == SHOW_GREETING || menu.eMenuState == TOPIC_CLICKED) && sub != undefined && sub.text.length > 1;
   var count = lineUp && players.length > 1 ? skips.length + "/" + players.length : "";
   // The line sits under the subtitle, so a new subtitle of another height moves it too.
   var key = count + "|" + menu.ExitButton.CurrentPlatform + "|" + sub._x + "|" + sub._y + "|" + sub._width + "|" + sub.textHeight;
   if(self.skipLabel == undefined)
   {
      MakeText(self,"skipLabel",80,10);
      MakeText(self,"skipCount",81,10);
      self.skipLabel.autoSize = "left";
      self.skipCount.autoSize = "left";
   }
   if(self.skipCount.shown == key)
   {
      return undefined;
   }
   self.skipCount.shown = key;

   var shown = count != "";
   self.skipLabel._visible = shown;
   self.skipCount._visible = shown;
   var icon = shown ? SkipIcon() : self.skipIcon;
   icon._visible = shown;
   if(!shown)
   {
      return undefined;
   }

   // The options' size, which the list may only have had since the last update.
   var size = Math.round(OptionSize() * 0.62);
   self.skipLabel.setNewTextFormat(NameFormat(size));
   self.skipLabel.text = "Skip";
   self.skipLabel.textColor = WHITE;
   self.skipLabel._alpha = 70;
   self.skipCount.setNewTextFormat(NameFormat(size));
   self.skipCount.text = count;
   self.skipCount.textColor = skips.length > 0 ? GOLD : WHITE;
   self.skipCount._alpha = skips.length > 0 ? 100 : 70;

   var gap = Math.round(size * 0.45);
   var centre = sub._x + sub._width / 2;
   var y = sub._y + sub.textHeight + 10;
   var lineHeight = self.skipLabel._height;
   self.skipLabel._y = y;
   self.skipCount._y = y;
   icon._xscale = 100;
   icon._yscale = 100;
   var scale = lineHeight * 0.95 / icon._height * 100;
   icon._xscale = scale;
   icon._yscale = scale;
   var iconWidth = icon._width;
   PlaceIcon(icon,centre - iconWidth / 2,y + (lineHeight - icon._height) / 2);
   self.skipLabel._x = centre - iconWidth / 2 - gap - self.skipLabel._width;
   self.skipCount._x = centre + iconWidth / 2 + gap;
}

function DrawTags(aDelta)
{
   var listUp = menu.eMenuState == TOPIC_LIST_SHOWN || picked >= 0;
   var listAlpha = menu.TopicListHolder._alpha != undefined ? menu.TopicListHolder._alpha : 100;
   var rows = [];     // the options with names on them: {topic, entry, members}
   var rowFor = {};   // topic index -> its row
   var i = 0;
   while(i < players.length)
   {
      var p = players[i];
      var tag = tags[i];
      if(tag == undefined)
      {
         tag = MakeTag(i);
         tags[i] = tag;
      }
      var hover = p.self ? (lastHover >= 0 ? lastHover : -1) : p.hover;
      var idle = p.self ? localIdle : p.idle;
      var confirmed = p.vote >= 0;
      var topic = confirmed ? p.vote : hover;
      var e = listUp && topic >= 0 ? EntryFor(topic) : undefined;
      tag.crownWidth = p.leader ? tag.crownSize + tag.crownGap : 0;

      // Gold when confirmed (with a sweep of light over the crown and name as it turns), grey when idle, white otherwise.
      if(confirmed && tag.shownVote != p.vote)
      {
         if(tag.sheen != undefined)
         {
            tag.sheen.removeMovieClip();
         }
         tag.sheen = MakeSheen(tag,3,tag.crownWidth + tag.tf._width,tag.tf._height);
      }
      tag.shownVote = confirmed ? p.vote : -1;
      var target = confirmed ? GOLD : (idle ? GREY : WHITE);
      if(tag.color != target)
      {
         var rate = target == GREY ? aDelta / 1000 : aDelta / 250;
         tag.color = Mix(tag.color,target,Math.min(1,rate * 4));
         if(ColorDistance(tag.color,target) < 3)
         {
            tag.color = target;
         }
         tag.tf.textColor = tag.color;
         tag.crownColor.setRGB(tag.color);
      }
      tag.crown._visible = p.leader;
      if(!StepSheen(tag.sheen))
      {
         tag.sheen = undefined;
      }

      // On a pick, the names on the other options fade out.
      var wantAlpha = e == undefined ? 0 : (picked >= 0 && topic != picked ? 0 : 100);
      tag.fade += (wantAlpha - tag.fade) * Math.min(1,aDelta / 120);
      tag._alpha = tag.fade * listAlpha / 100;
      tag._visible = tag._alpha > 1;
      if(e != undefined)
      {
         var row = rowFor[String(topic)];
         if(row == undefined)
         {
            row = {topic:topic,entry:e,members:[]};
            rowFor[String(topic)] = row;
            rows.push(row);
         }
         row.members.push({player:p,tag:tag,order:i});
      }
      else if(tag.tf.text != p.name)
      {
         SetTagText(tag,p.name);
      }
      i++;
   }
   // Players who left the conversation.
   while(tags.length > players.length)
   {
      tags.pop().removeMovieClip();
   }

   var r = 0;
   while(r < rows.length)
   {
      LayOutRow(rows[r],r,listAlpha);
      r++;
   }
   while(r < mores.length)
   {
      mores[r]._visible = false;
      r++;
   }
}

function SetTagText(aTag, aText)
{
   // New text takes the field's format, which has no colour.
   aTag.tf.text = aText;
   aTag.tf.textColor = aTag.color;
}

// How wide aText is in the tags' font, as an autosized field shows it.
function Measure(aText)
{
   if(self.measureTf == undefined)
   {
      self.measureTf = MakeText(self,"STR_Measure",90,10);
      self.measureTf._visible = false;
      self.measureTf.setNewTextFormat(tags[0].tf.getTextFormat());
   }
   var w = widths[aText];
   if(w == undefined)
   {
      self.measureTf.text = aText;
      w = self.measureTf._width;
      widths[aText] = w;
   }
   return w;
}

function Shorten(aName, aChars)
{
   if(aName.length <= aChars)
   {
      return aName;
   }
   // The font may lack the ellipsis: an empty glyph measures as narrow as nothing.
   if(self.ellipsis == undefined)
   {
      self.ellipsis = Measure("\u2026") > Measure("") ? "\u2026" : "...";
   }
   return aName.substr(0,aChars) + self.ellipsis;
}

// The x, in this clip, where names must end: the screen's safe area, as the game's own menus find it (GlobalFunc).
function RightEdge()
{
   var pt = {x:Stage.width,y:0};
   if(Stage.visibleRect != undefined)
   {
      var safe = Stage.safeRect != undefined ? Stage.safeRect.x : 0;
      pt.x = Stage.visibleRect.x + Stage.visibleRect.width - safe;
   }
   self.globalToLocal(pt);
   return pt.x;
}

// The width of names in a row, each shortened to aChars letters, aGap apart, with aMore after them if set.
function RowWidth(aShown, aChars, aGap, aMore)
{
   var w = 0;
   var i = 0;
   while(i < aShown.length)
   {
      var m = aShown[i];
      w += (i > 0 ? aGap : 0) + m.tag.crownWidth + Measure(Shorten(m.player.name,aChars));
      i++;
   }
   if(aMore != undefined)
   {
      w += aGap + Measure(aMore);
   }
   return w;
}

// Puts an option's names after its text, in the party's order with the leader and this player first. Too wide for the
// screen: smaller gaps, then shorter names, then the last ones fold into "+N" (the leader, this player and confirmed
// votes fold last).
function LayOutRow(aRow, aIndex, aListAlpha)
{
   var members = aRow.members;
   members.sort(function(a, b)
   {
      return Rank(a,false) - Rank(b,false);
   });
   var first = members[0].tag;
   var tf = aRow.entry.textField;
   var pt = {x:TextLeft(tf) + tf.textWidth + 20,y:tf._y + 2 + (FirstLineHeight(tf) - first.tf._height) / 2};
   aRow.entry.localToGlobal(pt);
   self.globalToLocal(pt);
   var room = RightEdge() - pt.x;

   var longest = 0;
   var i = 0;
   while(i < members.length)
   {
      longest = Math.max(longest,members[i].player.name.length);
      i++;
   }
   var shown = members.slice();
   var gap = 14;
   var chars = longest;
   var more = undefined;
   if(RowWidth(shown,chars,gap) > room)
   {
      gap = 8;
      while(chars > 5 && RowWidth(shown,chars,gap) > room)
      {
         chars--;
      }
      // Fold the lowest-ranked names until the rest and "+N" fit; one name always shows.
      var folded = members.slice();
      folded.sort(function(a, b)
      {
         return Rank(b,true) - Rank(a,true);
      });
      var hidden = [];
      while(shown.length > 1 && RowWidth(shown,chars,gap,more) > room)
      {
         var out = folded[hidden.length];
         hidden.push(out);
         var k = 0;
         while(k < shown.length)
         {
            if(shown[k] == out)
            {
               shown.splice(k,1);
               break;
            }
            k++;
         }
         more = "+" + hidden.length;
      }
      // With fewer names, the rest may fit longer again.
      while(chars < longest && RowWidth(shown,chars + 1,gap,more) <= room)
      {
         chars++;
      }
   }

   var x = pt.x;
   var visible = {};
   i = 0;
   while(i < shown.length)
   {
      var m = shown[i];
      var tag = m.tag;
      var text = Shorten(m.player.name,chars);
      if(tag.tf.text != text)
      {
         SetTagText(tag,text);
      }
      tag.crown._x = 0;
      tag.crown._y = (tag.tf._height - tag.crownSize) / 2;
      tag.tf._x = tag.crownWidth;
      tag._x = x;
      tag._y = pt.y;
      x += tag.crownWidth + tag.tf._width + gap;
      visible[m.order] = true;
      i++;
   }

   var moreClip = mores[aIndex];
   if(more == undefined)
   {
      moreClip._visible = false;
      return undefined;
   }
   if(moreClip == undefined)
   {
      moreClip = self.createEmptyMovieClip("STR_More" + aIndex,200 + aIndex);
      moreClip.tf = MakeText(moreClip,"tf",1,10);
      moreClip.tf.setNewTextFormat(first.tf.getTextFormat());
      mores[aIndex] = moreClip;
   }
   var anyConfirmed = false;
   var fade = 0;
   i = 0;
   while(i < members.length)
   {
      var hiddenMember = members[i];
      if(!visible[hiddenMember.order])
      {
         hiddenMember.tag._visible = false;
         anyConfirmed = anyConfirmed || hiddenMember.player.vote >= 0;
         fade = Math.max(fade,hiddenMember.tag.fade);
      }
      i++;
   }
   moreClip.tf.text = more;
   moreClip.tf.textColor = anyConfirmed ? GOLD : WHITE;
   moreClip._x = x;
   moreClip._y = pt.y;
   moreClip._alpha = fade * aListAlpha / 100;
   moreClip._visible = moreClip._alpha > 1;
}

// Lower first. Shown: the leader, this player, then the party's order. Folding (aKeep): the leader, this player,
// confirmed votes, then the party's order.
function Rank(aMember, aKeep)
{
   var p = aMember.player;
   var rank = p.leader ? 0 : (p.self ? 1 : (aKeep && p.vote >= 0 ? 2 : 3));
   return rank * 100 + aMember.order;
}

this.onEnterFrame = function()
{
   var now = getTimer();
   var delta = Math.min(100,now - self.lastFrame);
   self.lastFrame = now;

   var hover = -1;
   if(self.menu.eMenuState == self.TOPIC_LIST_SHOWN && self.list.selectedEntry != undefined)
   {
      hover = self.list.selectedEntry.topicIndex;
   }
   if(hover != self.lastHover)
   {
      self.lastHover = hover;
      self.Report(hover,"STR_Hover");
      self.Active();
   }
   if(_root._xmouse != self.lastMouseX || _root._ymouse != self.lastMouseY)
   {
      self.lastMouseX = _root._xmouse;
      self.lastMouseY = _root._ymouse;
      self.Active();
   }
   if(!self.localIdle && now - self.lastActive > self.IDLE_MS)
   {
      self.localIdle = true;
      self.Report(1,"STR_Idle");
   }

   self.DrawEntries();
   self.DrawTags(delta);
   self.UpdateSkips();
   if(!self.StepSheen(self.pickSheen))
   {
      self.pickSheen = undefined;
   }
};

Report(0,"STR_Log:loaded; option text size " + OptionSize() + ", names in " + NAME_FONT);
