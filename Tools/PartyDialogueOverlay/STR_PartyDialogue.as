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
//   has a crown.
// - the pick in gold with the same sweep, the rest dimmed and the names on the other options fading, before it plays
// - a small mark before options whose line moves a quest along
// - under the subtitle while a line plays: SKIP, the button's icon and how many asked, as in "SKIP (icon) 1/3"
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
var skipIconName;        // the button icon attached to the menu, see SkipIcon
var skips = [];           // who asked to skip the line (only counted)
var quest = {};           // topic index -> true for options that move a quest along
var tags = [];            // a name clip per player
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

function Crown(aClip)
{
   aClip.beginFill(0xFFFFFF,100);
   aClip.moveTo(0,8);
   aClip.lineTo(0,2);
   aClip.lineTo(3,5);
   aClip.lineTo(5.5,0);
   aClip.lineTo(8,5);
   aClip.lineTo(11,2);
   aClip.lineTo(11,8);
   aClip.lineTo(0,8);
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

// The icon of the button that skips a line (a click on PC, the confirm button on a gamepad, see
// DialogueMenu.onItemSelect), from the menu's own library, as its Exit button gets its icon. Enderal's and the vanilla
// menu have Mouse1 and PS3_A but no 360_A; Veldun's has no mouse icons. Without one there is no prompt, just the count.
function SkipIconName()
{
   var platform = menu.ExitButton.CurrentPlatform;
   if(platform == 3 || platform == 5)
   {
      return "PS3_A";
   }
   return platform == 1 || platform == 2 || platform == 4 ? "360_A" : "Mouse1";
}

// Attached to the menu itself, so attachMovie finds the menu's symbols; this movie's library has none.
function SkipIcon()
{
   var name = SkipIconName();
   if(skipIconName != name)
   {
      skipIconName = name;
      menu.STR_SkipIcon.removeMovieClip();
      var holder = menu.createEmptyMovieClip("STR_SkipIcon",menu.getNextHighestDepth());
      holder.art = holder.attachMovie(name,"art",1);
   }
   return menu.STR_SkipIcon.art != undefined ? menu.STR_SkipIcon : undefined;
}

// A small-caps label beside the icon: the subtitle's colour, muted, so it sits behind the line.
function SkipFormat(aSize)
{
   var fmt = NameFormat(aSize);
   fmt.letterSpacing = 1.5;
   return fmt;
}

// While a line plays with two players or more: "SKIP", the button's icon and how many asked ("1/3"), centred under the
// subtitle. Only the count changes colour (gold once someone asked), so it's what the eye catches. Run every frame, as
// a line starting or ending isn't a state update; it only redraws on a change.
function UpdateSkips()
{
   var sub = menu.SubtitleText;
   var lineUp = (menu.eMenuState == SHOW_GREETING || menu.eMenuState == TOPIC_CLICKED) && sub != undefined && sub.text.length > 1;
   var count = lineUp && players.length > 1 ? skips.length + "/" + players.length : "";
   if(self.skipLabel == undefined)
   {
      MakeText(self,"skipLabel",80,10);
      MakeText(self,"skipCount",81,10);
      self.skipLabel.autoSize = "left";
      self.skipCount.autoSize = "left";
   }
   if(self.skipCount.shown == count)
   {
      return undefined;
   }
   self.skipCount.shown = count;

   var shown = count != "";
   var icon = shown ? SkipIcon() : undefined;
   self.skipLabel._visible = shown;
   self.skipCount._visible = shown;
   menu.STR_SkipIcon._visible = icon != undefined;
   if(!shown || sub == undefined)
   {
      return undefined;
   }

   // The options' size, which the list may only have had since the last update.
   var size = Math.round(OptionSize() * 0.62);
   self.skipLabel.setNewTextFormat(SkipFormat(size));
   self.skipLabel.text = "SKIP";
   self.skipLabel.textColor = WHITE;
   self.skipLabel._alpha = 70;
   self.skipCount.setNewTextFormat(SkipFormat(size));
   self.skipCount.text = count;
   self.skipCount.textColor = skips.length > 0 ? GOLD : WHITE;
   self.skipCount._alpha = skips.length > 0 ? 100 : 70;

   var gap = Math.round(size * 0.5);
   var iconWidth = 0;
   if(icon != undefined)
   {
      icon.art._height = self.skipLabel.textHeight * 1.1;
      icon.art._xscale = icon.art._yscale;
      iconWidth = icon.art._width + gap;
   }
   var width = self.skipLabel._width + gap + iconWidth + self.skipCount._width;
   var x = sub._x + (sub._width - width) / 2;
   var y = sub._y + sub.textHeight + 10;
   self.skipLabel._x = x;
   self.skipLabel._y = y;
   self.skipCount._x = x + self.skipLabel._width + gap + iconWidth;
   self.skipCount._y = y;
   if(icon != undefined)
   {
      // Centred on the text's line.
      var pt = {x:x + self.skipLabel._width + gap,y:y + (self.skipLabel._height - icon.art._height) / 2};
      self.localToGlobal(pt);
      menu.globalToLocal(pt);
      var bounds = icon.art.getBounds(icon);
      icon._x = pt.x - bounds.xMin;
      icon._y = pt.y - bounds.yMin;
   }
}

function DrawTags(aDelta)
{
   var listUp = menu.eMenuState == TOPIC_LIST_SHOWN || picked >= 0;
   var listAlpha = menu.TopicListHolder._alpha != undefined ? menu.TopicListHolder._alpha : 100;
   var row = {};      // topic index -> x where the next name on that option goes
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
      if(tag.tf.text != p.name)
      {
         // New text takes the field's format, which has no colour.
         tag.tf.text = p.name;
         tag.tf.textColor = tag.color;
      }
      var hover = p.self ? (lastHover >= 0 ? lastHover : -1) : p.hover;
      var idle = p.self ? localIdle : p.idle;
      var confirmed = p.vote >= 0;
      var topic = confirmed ? p.vote : hover;
      var e = listUp && topic >= 0 ? EntryFor(topic) : undefined;
      var crownWidth = p.leader ? 15 : 0;

      // Gold when confirmed (with a sweep of light over the crown and name as it turns), grey when idle, white otherwise.
      if(confirmed && tag.shownVote != p.vote)
      {
         if(tag.sheen != undefined)
         {
            tag.sheen.removeMovieClip();
         }
         tag.sheen = MakeSheen(tag,3,crownWidth + tag.tf._width,tag.tf._height);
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
         var tf = e.textField;
         var key = String(topic);
         var pt = {x:TextLeft(tf) + tf.textWidth + 20,y:tf._y + 2 + (FirstLineHeight(tf) - tag.tf._height) / 2};
         e.localToGlobal(pt);
         self.globalToLocal(pt);
         var x = row[key] != undefined ? row[key] : pt.x;
         tag.crown._x = 0;
         tag.crown._y = (tag.tf._height - 8) / 2;
         tag.tf._x = crownWidth;
         tag._x = x;
         tag._y = pt.y;
         row[key] = x + crownWidth + tag.tf._width + 14;
      }
      i++;
   }
   // Players who left the conversation.
   while(tags.length > players.length)
   {
      tags.pop().removeMovieClip();
   }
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
