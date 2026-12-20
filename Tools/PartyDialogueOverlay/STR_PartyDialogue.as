// STR_PartyDialogue.swf: the party's layer over the dialogue menu (DialogueMenu.swf), on the leader's game and in the
// members' party dialogue menu alike. PartyDialogueService loads it into _root.DialogueMenu_mc.STR_Party and calls
// STR_Update (the votes and who's on which option) and STR_Play (the menu's side of playing the option the party settled
// on: the click animation; the game plays the topic itself); it reports the option this player is on through the menu's
// TopicClicked callback with a second argument, which the game's handler ignores (it takes exactly one). The menu itself is left as it is: tags and dots are drawn inside the list's entry
// clips, so they move, fade and scroll with them.
//
// Build: Tools/PartyDialogueOverlay/build.sh (FFDec compiles this into frame 1).

var self = this;
var menu = _root.DialogueMenu_mc;
var list = menu.TopicList;

var TOPIC_LIST_SHOWN = 1; // DialogueMenu.eMenuState
var TOPIC_CLICKED = 2;
var GOLD = 0xD4AF5F;      // the option the vote picked
var DIM = 0x4A4A4A;       // the others meanwhile

var voteMode = false;     // two or more options and players: a click is a vote, the list stays up
var votes = {};           // topic index -> "<font color>name</font>  ..." of who voted for it
var hovers = {};          // topic index -> colors of the other players on it
var picked = -1;          // topic index the vote picked, shown in gold until it plays
var lastHover = -2;

// "M|mode|picked", then "V|topic|rrggbb|name" per vote and "H|topic|rrggbb" per other player's selection.
function STR_Update(aState)
{
   var lines = String(aState).split("\n");
   var head = lines[0].split("|");
   voteMode = head[1] == "1";
   var newPicked = Number(head[2]);
   if(newPicked != picked)
   {
      if(newPicked >= 0 && menu.eMenuState == TOPIC_LIST_SHOWN)
      {
         // Scrolled into view; the gold is drawn by Draw.
         list.SetSelectedTopic(newPicked);
      }
      else if(picked >= 0)
      {
         // Back to the menu's own colors.
         list.UpdateList();
      }
      picked = newPicked;
   }
   votes = {};
   hovers = {};
   var i = 1;
   while(i < lines.length)
   {
      var f = lines[i].split("|");
      if(f[0] == "V")
      {
         votes[f[1]] = (votes[f[1]] == undefined ? "" : votes[f[1]] + "   ") + "<font color=\'#" + f[2] + "\'>" + f[3] + "</font>";
      }
      else if(f[0] == "H")
      {
         if(hovers[f[1]] == undefined)
         {
            hovers[f[1]] = new Array();
         }
         hovers[f[1]].push(parseInt(f[2],16));
      }
      i++;
   }
   HookClicks();
   Draw();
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
   var offset = holder.TextCopy_mc._y - list._y - list.Entry4._y;
   holder.TextCopy_mc.textField._y = 6.25 - offset;
   return true;
}

// A vote doesn't play the clicked option's animation: the list stays up with the tags, and another click changes it.
function HookClicks()
{
   if(menu.STR_OriginalSelectionClick != undefined)
   {
      return undefined;
   }
   menu.STR_OriginalSelectionClick = menu.onSelectionClick;
   menu.onSelectionClick = function()
   {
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
         this.STR_OriginalSelectionClick();
      }
   };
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

function Dot(aClip, aX, aY, aRadius, aColor)
{
   aClip.beginFill(aColor,90);
   aClip.moveTo(aX + aRadius,aY);
   var a = 1;
   while(a <= 16)
   {
      var t = a * 3.141592653589793 / 8;
      aClip.lineTo(aX + aRadius * Math.cos(t),aY + aRadius * Math.sin(t));
      a++;
   }
   aClip.endFill();
}

function Draw()
{
   var i = 0;
   while(i < list.iMaxItemsShown)
   {
      var e = list.GetClipByIndex(i);
      if(e != undefined && e.textField != undefined)
      {
         var tf = e.textField;
         if(e.STR_Tag == undefined)
         {
            e.createTextField("STR_Tag",16001,0,0,10,10);
            var fmt = tf.getTextFormat();
            fmt.size = Math.round((fmt.size > 0 ? fmt.size : 20) * 0.72);
            fmt.align = "left";
            e.STR_Tag.setNewTextFormat(fmt);
            e.STR_Tag.embedFonts = tf.embedFonts;
            e.STR_Tag.html = true;
            e.STR_Tag.selectable = false;
            e.STR_Tag.multiline = false;
            e.STR_Tag.wordWrap = false;
            e.STR_Tag.autoSize = "left";
            e.createEmptyMovieClip("STR_Dots",16002);
         }
         var entry = e._visible && e.itemIndex != undefined ? list.EntriesA[e.itemIndex] : undefined;
         var key = entry == undefined ? undefined : String(entry.topicIndex);
         var html = key != undefined && votes[key] != undefined ? votes[key] : "";
         if(e.STR_Html != html)
         {
            e.STR_Tag.htmlText = html;
            e.STR_Html = html;
         }
         var left = TextLeft(tf);
         e.STR_Tag._x = left + tf.textWidth + 16;
         e.STR_Tag._y = tf._y + (tf._height - e.STR_Tag._height) / 2;
         e.STR_Dots.clear();
         var dots = key != undefined ? hovers[key] : undefined;
         if(dots != undefined)
         {
            var j = 0;
            while(j < dots.length)
            {
               Dot(e.STR_Dots,left - 12 - j * 10,tf._y + tf._height / 2,3.5,dots[j]);
               j++;
            }
         }
         if(picked >= 0 && entry != undefined)
         {
            tf.textColor = entry.topicIndex == picked ? GOLD : DIM;
         }
      }
      i++;
   }
}

// The option this player is on, while the list is up (-1 when it isn't).
this.onEnterFrame = function()
{
   var hover = -1;
   if(menu.eMenuState == self.TOPIC_LIST_SHOWN && list.selectedEntry != undefined)
   {
      hover = list.selectedEntry.topicIndex;
   }
   if(hover != self.lastHover)
   {
      self.lastHover = hover;
      gfx.io.GameDelegate.call("TopicClicked",[hover,"STR_Hover"]);
   }
   self.Draw();
};
