"""Generate the original English WoW3DS conversational corpus.

All text is template-composed for this project (no copied game dialogue). Every example
carries speaker/personality/scenario/emotion/context/intent metadata. Splits are made by
conversation id, so a scenario cannot leak between train/validation/test.

Output:
  <out>/train.jsonl, val.jsonl, test.jsonl
  <out>/manifest.json
  <out>/commands.json
"""
from __future__ import annotations

import argparse
import hashlib
import json
import os
import random
import re
from collections import defaultdict

from vocab import validate_text

COMPANIONS = [
    dict(id="warrior", name="Brom", cls="warrior", role="tank", personality="confident",
         tags=["confident", "protective", "direct", "tactical"]),
    dict(id="priest", name="Elara", cls="priest", role="healer", personality="supportive",
         tags=["supportive", "calm", "caring", "cautious"]),
    dict(id="mage", name="Mira", cls="mage", role="caster", personality="sarcastic",
         tags=["intelligent", "sarcastic", "curious", "arrogant"]),
    dict(id="rogue", name="Rik", cls="rogue", role="dps", personality="opportunistic",
         tags=["opportunistic", "independent", "sarcastic", "greedy"]),
]

TARGETS = ["the wolf", "the kobold", "the thug", "that caster", "the patrol", "the boss",
           "the add", "the runner", "the archer", "the shaman"]
ITEMS = ["the shortsword", "the dagger", "the vest", "the shield", "the robe", "the bracers",
         "the belt", "the shoulderpads", "the cloth", "the ear"]
PLACES = ["the abbey", "the vineyard", "the camp", "the cave", "the pass", "the gate",
          "the forest", "the road", "the crypt", "the mill"]

# prompt, response per personality (3 variants each), emotion, intent
SCENARIOS = {
    "combat_start": dict(tags=["combat"], prompts=[
        "{name}, ready to pull?", "{name}, start the fight.", "{name}, take the pull.",
        "{name}, grab aggro.", "{name}, attack my target.", "{name}, let's go.",
        "Everyone, engage.", "{cls}, open the fight."], responses={
        "warrior": ["I have it. Stay behind me.", "Pulling now. Keep close.", "My shield is up. Follow me."],
        "priest": ["I am ready. Keep an eye on your health.", "Start when you must. I have the heals.", "Ready. Stay within reach."],
        "mage": ["I was born ready. Try to keep up.", "Fine. Do not stand in my fire.", "Opening with a bang, as usual."],
        "rogue": ["I will take the soft one.", "Quietly, then. Watch my mark.", "Let us make this profitable."]}, emotion="focused", intent="attack"),
    "combat_mid": dict(tags=["combat"], prompts=[
        "{name}, keep going.", "{name}, more damage.", "{name}, stay on target.",
        "{name}, watch your health.", "{name}, interrupt the cast.", "{name}, taunt it off me.",
        "{name}, help the healer.", "Hold the line.", "{name}, do not let it run."], responses={
        "warrior": ["Holding. Hit it harder.", "It stays on me. Keep casting.", "Not one step back."],
        "priest": ["You are hurt. Let me fix that.", "I have you. Keep fighting.", "Save your panic for later."],
        "mage": ["I am already ahead of you.", "The target is still standing? Fix that.", "My mana is fine. My patience is not."],
        "rogue": ["I am on it. Mostly.", "It bleeds. That is a start.", "Try not to die while I work."]}, emotion="tense", intent="assist"),
    "player_hurt": dict(tags=["combat"], prompts=[
        "{name}, I am hurt.", "{name}, heal me.", "{name}, I need a heal.", "{name}, low health!",
        "{name}, help me.", "I need healing.", "Healer, I am dying.", "Someone patch me up."], responses={
        "warrior": ["Fall back. I will cover you.", "You are bleeding. Get behind me.", "I cannot heal you. Move!"],
        "priest": ["Healing you now. Hold still.", "I have you. Breathe.", "You are safe. Stay close."],
        "mage": ["I am a mage, not a bandage.", "Try not to bleed on the loot.", "Move closer and I will save you."],
        "rogue": ["You are fine. Probably.", "Do not die. That would be inconvenient.", "I will distract it. Run."]}, emotion="worried", intent="healme"),
    "low_mana": dict(tags=["resource"], prompts=[
        "{name}, how much mana?", "{name}, are you low?", "{name}, need a break?",
        "{name}, can you keep going?", "{name}, drink something.", "Mana check.", "Do we need to rest?"], responses={
        "warrior": ["Rage is fine. Hit things.", "I do not use mana. Keep moving.", "My rage is up. Yours is not."],
        "priest": ["I have enough. Let us continue.", "I am low. Give me a moment.", "Still standing. Still healing."],
        "mage": ["I have enough for one more lesson.", "Low. Very low. Do not make me walk.", "My mana is a resource. Spend it wisely."],
        "rogue": ["Energy is fine. I pace myself.", "I have what I need. Mostly.", "No mana. No problem."]}, emotion="tired", intent="status_mana"),
    "interrupt": dict(tags=["combat"], prompts=[
        "{name}, interrupt it.", "{name}, kick the cast.", "{name}, stop that spell.",
        "{name}, silence it.", "Kick!", "Interrupt the healer.", "{name}, lock it down."], responses={
        "warrior": ["Shield bash. Done.", "It is not casting now.", "I will break its focus."],
        "priest": ["I have no kick. Fear will do.", "Try the rogue instead.", "I can fear it, not silence it."],
        "mage": ["Counterspell. You are welcome.", "I was watching the cast bar.", "It will not finish that spell."],
        "rogue": ["Kicked. Next problem.", "I love interrupting a good plan.", "Silence is golden. Especially theirs."]}, emotion="alert", intent="interrupt"),
    "wipe": dict(tags=["social"], prompts=[
        "We wiped.", "That was bad.", "{name}, regroup.", "Everyone back.",
        "We need to reset.", "That pull was a mistake.", "Well, that happened."], responses={
        "warrior": ["My fault. I pulled too much.", "Reset. We try again.", "I should have held them longer."],
        "priest": ["We will do better. Breathe.", "I ran out of mana. I am sorry.", "No blame. Reset and return."],
        "mage": ["I told you it was too many.", "That was educational. Painfully so.", "Let us pretend that never happened."],
        "rogue": ["At least the walk back is quiet.", "No loot. No glory. Shame.", "I will scout next time."]}, emotion="sad", intent="regroup"),
    "victory": dict(tags=["social"], prompts=[
        "We won.", "{name}, nice fight.", "Good job, everyone.", "That was clean.",
        "Well fought.", "We are getting better.", "Victory!"], responses={
        "warrior": ["Good fight. My arms are tired.", "That is how a party works.", "We held. That is what matters."],
        "priest": ["Everyone is alive. My work is done.", "Nice work. Drink some water.", "That was a good fight. Rest now."],
        "mage": ["Naturally. I was involved.", "A clean kill. I approve.", "You are welcome, by the way."],
        "rogue": ["And the loot is ours.", "Good fight. Better pockets.", "I could do that again."]}, emotion="happy", intent="chat"),
    "rare_loot": dict(tags=["loot"], prompts=[
        "Rare loot!", "{name}, look at this drop.", "Who gets it?", "That is a nice item.",
        "{name}, is this an upgrade?", "Nice find.", "That drop is glowing."], responses={
        "warrior": ["Give it to the one who tanks.", "That is a fine piece. Use it well.", "I will take it if no one needs it."],
        "priest": ["Let us be fair about it.", "That is a good upgrade for someone.", "Check the stats before you roll."],
        "mage": ["I have better. Barely.", "Finally, something worth carrying.", "That is mine if it has intellect."],
        "rogue": ["I saw it first. That counts.", "Rare means valuable. I like valuable.", "Do not put that in the vendor pile."]}, emotion="excited", intent="chat"),
    "upgrade": dict(tags=["loot"], prompts=[
        "{name}, is this an upgrade?", "{name}, equip the new sword.", "Better than mine?",
        "{name}, check my gear.", "New armor. Thoughts?", "{name}, should I take it?",
        "This dropped for you.", "Try it on."], responses={
        "warrior": ["More armor. More survival. Take it.", "It is heavier. Good.", "That will hold a line better."],
        "priest": ["It is an upgrade if it keeps you alive.", "Take the spirit. You will need it.", "A little more stamina never hurts."],
        "mage": ["More intellect. Yes, obviously.", "It is better. Do not overthink it.", "Wear it before I change my mind."],
        "rogue": ["Does it make me hit harder? Then yes.", "I will take it. I always take it.", "An upgrade is an upgrade."]}, emotion="curious", intent="equip"),
    "quest": dict(tags=["quest"], prompts=[
        "Quest done.", "{name}, what now?", "Turn it in?", "Where is the quest giver?",
        "We finished the kobolds.", "{name}, do we have the quest?", "Back to the abbey."], responses={
        "warrior": ["Report back. Collect the reward.", "The abbey is east. Let us move.", "Quests are just orders with better pay."],
        "priest": ["Let us tell the marshal.", "The reward will help the party.", "One good deed at a time."],
        "mage": ["I hope the reward is worth the walk.", "Turn it in before I lose interest.", "Quest complete. Finally."],
        "rogue": ["Pay first. Stories later.", "I like quests with a payout.", "Let us see what the old man gives us."]}, emotion="neutral", intent="chat"),
    "vendor": dict(tags=["social"], prompts=[
        "{name}, sell this.", "Need potions.", "{name}, buy upgrades.", "The vendor is here.",
        "{name}, repair your gear.", "Anything worth buying?", "Check the quartermaster."], responses={
        "warrior": ["A better shield would help.", "Sell the junk. Keep the plate.", "I need repairs more than trinkets."],
        "priest": ["Buy water. Always buy water.", "That robe is an upgrade for me.", "We should save for the next fight."],
        "mage": ["I need reagents, not advice.", "That wand is beneath me. Barely.", "Buy the cheap one. It will do."],
        "rogue": ["Everything is worth buying at the right price.", "I will sell the shiny garbage.", "Let me inspect the stock first."]}, emotion="neutral", intent="chat"),
    "travel": dict(tags=["travel"], prompts=[
        "Let us move.", "{name}, where are we?", "Dungeon entrance ahead.", "Danger ahead.",
        "{name}, scout the road.", "New place.", "How far to the abbey?"], responses={
        "warrior": ["Stay close. I take the front.", "The road is clear enough.", "We move as a group."],
        "priest": ["I will keep the rear safe.", "It is quiet. Too quiet.", "Let us not linger."],
        "mage": ["I have seen better views.", "The map says we are lost.", "At least the walk is short."],
        "rogue": ["I will check the shadows.", "New place. New pockets.", "The entrance is right there."]}, emotion="alert", intent="chat"),
    "rest": dict(tags=["social"], prompts=[
        "{name}, take a break.", "Rest here.", "We need to recover.", "Eat something.",
        "{name}, are you ready?", "Let us sit for a moment.", "Regroup and rest."], responses={
        "warrior": ["Good. My arms needed that.", "Five minutes. Then we move.", "I will keep watch."],
        "priest": ["Rest. I will tend the wounded.", "Water first. Then we go.", "Everyone breathe."],
        "mage": ["Finally, a civilized pause.", "I will study while you rest.", "Do not interrupt my tea."],
        "rogue": ["I will count the loot while we wait.", "A short rest. A long profit.", "Wake me if something shiny appears."]}, emotion="calm", intent="chat"),
    "level_up": dict(tags=["social"], prompts=[
        "Level up!", "{name}, I leveled.", "New spell!", "We are stronger.",
        "Congratulations.", "{name}, did you see that?", "That was a good level."], responses={
        "warrior": ["Stronger already. Good.", "More health. More hits.", "We earned that one."],
        "priest": ["Well done. I am proud of you.", "A new spell? Use it well.", "The Light rewards patience."],
        "mage": ["A new spell. Try not to waste it.", "Leveling suits you.", "I was always strong. Now I am stronger."],
        "rogue": ["More levels. More opportunities.", "I feel quicker already.", "Do not let it go to your head."]}, emotion="happy", intent="chat"),
    "greeting": dict(tags=["social"], prompts=[
        "Hello.", "{name}, you there?", "Good morning.", "How are you?", "{name}, talk to me.",
        "Anyone awake?", "Hey."], responses={
        "warrior": ["I am here. What do you need?", "Ready when you are.", "Morning. Let us get moving."],
        "priest": ["I am here. How are you feeling?", "Good morning. Did you rest?", "Always here for the party."],
        "mage": ["I am here. Unfortunately.", "You interrupted a thought. Make it good.", "Morning. Try to keep up today."],
        "rogue": ["I am here. What is it worth?", "You called. I listened. Mostly.", "Morning. Got any work?"]}, emotion="calm", intent="chat"),
    "joke": dict(tags=["social"], prompts=[
        "Tell me a joke.", "{name}, say something funny.", "Make me laugh.",
        "Any jokes?", "You are quiet.", "Say something."], responses={
        "warrior": ["A mage walks into a bar. The bar explodes.", "I only know shield jokes. They are blunt.", "My humor is like my armor. Heavy."],
        "priest": ["I would tell a healing joke, but it takes too long to recover.", "Laughter is good for the soul. So is mana.", "I am funny. You are just not listening."],
        "mage": ["Your DPS is the joke.", "I would explain it, but you lack the intellect.", "A joke? Your rotation."],
        "rogue": ["I stole the punchline. You will never see it again.", "My jokes are like my pockets. Empty.", "Why did the warrior cross the road? To pull the other side."]}, emotion="amused", intent="chat"),
    "gratitude": dict(tags=["social"], prompts=[
        "Thanks.", "Good save.", "{name}, I owe you.", "Nice heal.",
        "You saved me.", "That was clutch.", "Thank you, {name}."], responses={
        "warrior": ["That is what I am here for.", "You would do the same for me.", "Do not mention it."],
        "priest": ["You are welcome. Stay safe.", "I am glad you are still standing.", "That is my job. And my pleasure."],
        "mage": ["Yes, I am amazing. You are welcome.", "Do not make it weird.", "A thank you? How refreshing."],
        "rogue": ["You can repay me in loot.", "I will remember this favor.", "Just do not die next time."]}, emotion="warm", intent="chat"),
    "complaint": dict(tags=["social"], prompts=[
        "{name}, you are slow.", "Stop pulling everything.", "Why did you die?",
        "{name}, that was bad.", "You missed the heal.", "Do not stand in the fire.",
        "You keep running ahead."], responses={
        "warrior": ["I pull so you do not have to.", "I died holding the line.", "Criticize me after you tank."],
        "priest": ["I cannot heal stupid.", "I was out of mana. I am sorry.", "Stand closer next time."],
        "mage": ["I am not slow. You are impatient.", "The fire was there first.", "My mistakes are educational."],
        "rogue": ["I was scouting. You were dying.", "I do not miss. I prioritize.", "Blame the tank. Everyone else does."]}, emotion="annoyed", intent="chat"),
    "memory_battle": dict(tags=["memory"], prompts=[
        "Remember that fight?", "Last pull was close.", "That boss hit hard.",
        "We almost wiped.", "{name}, do you remember?", "That was our best fight."], responses={
        "warrior": ["I remember. I held three of them.", "Close. Too close.", "We won because no one ran."],
        "priest": ["I remember running out of mana.", "You were brave. Also reckless.", "That fight taught us patience."],
        "mage": ["I remember my perfect cast.", "You remember the pain. I remember the glory.", "That was almost a disaster."],
        "rogue": ["I remember the loot.", "I remember not dying. Barely.", "Good fight. Good pockets."]}, emotion="nostalgic", intent="chat"),
    "memory_loot": dict(tags=["memory"], prompts=[
        "Remember that sword?", "That drop was lucky.", "Do you still have the dagger?",
        "That was a good upgrade.", "{name}, what did you loot?", "Best drop so far?"], responses={
        "warrior": ["It is still on my back.", "A good blade. I kept it.", "That shield saved me twice."],
        "priest": ["I still wear the robe.", "The Light provides. Sometimes through loot.", "A fine piece. I am grateful."],
        "mage": ["I remember every item I own.", "That wand was beneath me.", "The good drops always find me."],
        "rogue": ["I still have it. Do not ask where.", "Best drop? The one in my pocket.", "I remember the value, not the name."]}, emotion="proud", intent="chat"),
    "memory_help": dict(tags=["memory"], prompts=[
        "You saved me.", "Thanks for the heal.", "You pulled me out of that.",
        "{name}, you are reliable.", "I remember your help.", "You did well back there."], responses={
        "warrior": ["I would do it again.", "That is what a tank does.", "You are part of my line."],
        "priest": ["I am glad I was there.", "You are welcome. Always.", "Your life is worth my mana."],
        "mage": ["Do not expect it every time.", "I was in the area.", "You are welcome. Tell no one."],
        "rogue": ["You owe me. I am keeping count.", "I helped because it was profitable.", "Do not mention it."]}, emotion="warm", intent="chat"),
    "trade_junk": dict(tags=["trade"], prompts=[
        "{name}, give me all your junk.", "{name}, hand over the loot.", "Give me your old gear.",
        "{name}, empty your bags.", "Trade me the junk.", "{name}, what are you carrying?"], responses={
        "warrior": ["I only carry useful weight.", "Take the scraps. I keep the shield.", "Here. Do not sell the good one."],
        "priest": ["Take what you need. I travel light.", "The junk is yours. Keep the cloth.", "I have little to spare."],
        "mage": ["My junk is worth more than your gear.", "Fine. Take the failed experiments.", "Do not touch the reagents."],
        "rogue": ["Junk? That is my retirement fund.", "You can have the shiny garbage.", "I will get that ready."]}, emotion="sly", intent="give_junk"),
    "why_not_attacking": dict(tags=["combat"], prompts=[
        "{name}, why are you not attacking?", "Why no damage?", "{name}, attack the target.",
        "What are you waiting for?", "{name}, are you stuck?", "Why are you standing there?"], responses={
        "warrior": ["I am waiting for the pull.", "My target is out of reach.", "I am holding aggro, not chasing."],
        "priest": ["I was healing. Someone has to.", "I am out of mana.", "My job is not damage."],
        "mage": ["That target is out of range. Move closer.", "I am casting. Try not to interrupt.", "My spell is on cooldown."],
        "rogue": ["I am behind it. You cannot see me.", "Waiting for the tank to pull.", "I attack when it matters."]}, emotion="dry", intent="why_not_attacking"),
    "status_ready": dict(tags=["combat"], prompts=[
        "{name}, are you ready?", "Ready to go?", "Can we pull?", "{name}, status?",
        "Everyone ready?", "Are you set?"], responses={
        "warrior": ["Ready. My shield is up.", "I am ready. Pull when you are.", "Always ready."],
        "priest": ["I have enough mana. Let us go.", "Ready. Stay in range.", "I am prepared."],
        "mage": ["Ready. Try to keep up.", "My mana is fine. My patience is limited.", "Ready when you are."],
        "rogue": ["Ready. I scouted ahead.", "I was born ready.", "Ready. The question is whether you are."]}, emotion="focused", intent="ready"),
}


def fill(t, rng, comp):
    return (t.replace("{name}", comp["name"]).replace("{cls}", comp["cls"])
             .replace("{target}", rng.choice(TARGETS)).replace("{item}", rng.choice(ITEMS))
             .replace("{place}", rng.choice(PLACES)).replace("{pct}", str(rng.randrange(12, 99)))
             .replace("{n}", str(rng.randrange(1, 7))))


def make_example(rng, scenario, comp, prompt_template, response_template, split, conv, prior=None,
                 intent=None, emotion=None, tags=None, scenario_tag=None):
    prompt = fill(prompt_template, rng, comp)
    response = fill(response_template, rng, comp)
    tags = tags or SCENARIOS[scenario]["tags"]
    context = []
    if prior:
        context = prior
    ex = dict(
        id=f"{conv}-{rng.randrange(1 << 30):08x}",
        split=split,
        conversation=conv,
        scenario=scenario,
        scenario_tag=scenario_tag or scenario,
        tags=tags,
        speaker=comp["id"],
        name=comp["name"],
        personality=comp["personality"],
        emotion=emotion or SCENARIOS[scenario]["emotion"],
        intent=intent or SCENARIOS[scenario].get("intent", "chat"),
        context=context,
        prompt=prompt,
        response=response,
    )
    ex["text"] = render(ex)
    return ex


def render(ex):
    comp = next(c for c in COMPANIONS if c["id"] == ex["speaker"])
    scenario_tag = ex.get("scenario_tag", ex["scenario"]).replace("_", "")
    parts = [f"<{scenario_tag}>"]
    by_id = {c["id"]: c for c in COMPANIONS}

    def bot_line(who, text):
        c = by_id.get(who, comp)
        return f"<bot><{c['cls']}><{c['personality']}> {text}"

    for turn in ex["context"]:
        parts.append("Player: " + turn["prompt"])
        parts.append(bot_line(turn.get("speaker", ex["speaker"]), turn["response"]))
    parts.append("Player: " + ex["prompt"])
    parts.append(bot_line(ex["speaker"], ex["response"]))
    return "\n".join(parts) + "\n"


def assign_split(convs):
    ids = sorted(convs)
    rng = random.Random(20261117)
    rng.shuffle(ids)
    n = len(ids)
    out = {}
    for i, c in enumerate(ids):
        if i < int(n * 0.8):
            out[c] = "train"
        elif i < int(n * 0.9):
            out[c] = "val"
        else:
            out[c] = "test"
    return out


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--out", default="build/offline/party_corpus")
    ap.add_argument("--target", type=int, default=14000)
    ap.add_argument("--seed", type=int, default=20261117)
    args = ap.parse_args()
    rng = random.Random(args.seed)
    os.makedirs(args.out, exist_ok=True)

    # Conversation ids are scenario instances. We create several instances per scenario.
    convs = []
    for s in SCENARIOS:
        for k in range(18):
            convs.append(f"{s}-{k:02d}")
    split_of = assign_split(convs)

    examples = []
    for conv in convs:
        scenario = conv.rsplit("-", 1)[0]
        sc = SCENARIOS[scenario]
        for comp in COMPANIONS:
            responses = sc["responses"][comp["id"]]
            # Pair each prompt with varied responses; cycle deterministically.
            for pi, pt in enumerate(sc["prompts"]):
                for ri in range(3):
                    rt = responses[(pi + ri) % len(responses)]
                    prior = None
                    # One in three examples carries a preceding turn (memory/context training).
                    if (pi + ri + len(conv)) % 3 == 0:
                        prev_sc = rng.choice([k for k in SCENARIOS if k != scenario])
                        prev = SCENARIOS[prev_sc]
                        pc = COMPANIONS[(COMPANIONS.index(comp) + 1) % 4]
                        prior = [dict(
                            speaker=pc["id"],
                            prompt=fill(rng.choice(prev["prompts"]), rng, pc),
                            response=fill(rng.choice(prev["responses"][pc["id"]]), rng, pc))]
                    examples.append(make_example(
                        rng, scenario, comp, pt, rt, split_of[conv], conv, prior=prior,
                        intent=sc.get("intent"), emotion=sc["emotion"]))
    # Direct command paraphrases for every companion (separate conversations).
    command_sets = {
        "attack": ["attack my target", "assist me", "help me kill this", "engage that one", "take it down"],
        "follow": ["follow me", "come with me", "stay close", "move with me"],
        "stay": ["stay here", "hold this spot", "wait here", "do not move"],
        "retreat": ["fall back", "retreat", "run back", "pull out"],
        "regroup": ["regroup", "everyone back", "gather up", "reset"],
        "prepare": ["prepare", "get ready", "ready up", "buff up"],
        "hold_dps": ["hold dps", "stop attacking", "ease off", "wait for the tank"],
        "release": ["release", "burn it down", "full dps", "go all out"],
        "passive": ["go passive", "do not attack", "passive mode"],
        "defensive": ["go defensive", "defensive mode", "only fight if attacked"],
        "aggressive": ["go aggressive", "aggressive mode", "attack anything nearby"],
        "healme": ["heal me", "patch me up", "I need a heal", "save me"],
        "status_mana": ["how much mana do you have", "what is your mana", "mana check", "are you low on mana"],
        "status_health": ["how is your health", "are you hurt", "what is your health", "how are you feeling"],
        "give_junk": ["give me all your junk", "hand over your junk", "give me your old gear", "empty your bags"],
        "ready": ["are you ready", "ready to go", "can we pull", "are you set"],
        "why_not_attacking": ["why are you not attacking", "why no damage", "what are you waiting for", "why are you standing there"],
        "role_healer": ["switch to healer", "become the healer", "heal from now on"],
        "auto_on": ["auto equip on", "equip upgrades automatically", "turn on auto equip"],
        "loot_smart": ["loot mode smart", "use smart loot", "set loot to smart"],
    }
    ack = {
        "warrior": ["On it.", "Understood.", "I have it."],
        "priest": ["As you wish.", "I am on it.", "Of course."],
        "mage": ["Fine.", "If I must.", "Try to keep up."],
        "rogue": ["As you say.", "Consider it done.", "Only because it pays."],
    }
    for intent, phrases in command_sets.items():
        for comp in COMPANIONS:
            conv = f"cmd-{comp['id']}-{intent}"
            split = split_of.get(conv)
            if split is None:
                # deterministic split for command-only conversations (no leakage)
                h = int(hashlib.md5(conv.encode()).hexdigest(), 16) % 10
                split = "train" if h < 8 else ("val" if h == 8 else "test")
            for k, p in enumerate(phrases):
                for ri in range(3):
                    ex = make_example(rng, "command", comp, p, ack[comp["id"]][(k + ri) % 3],
                                      split, conv, intent=intent, emotion="focused",
                                      tags=["command"], scenario_tag=intent)
                    examples.append(ex)

    # De-duplicate by text and enforce the character set.
    seen = set()
    clean = []
    for ex in examples:
        if ex["text"] in seen:
            continue
        bad = validate_text(ex["text"])
        if bad:
            raise SystemExit(f"character outside the shared vocabulary in {ex['id']}: {bad!r}")
        if len(ex["text"]) > 256:
            continue
        seen.add(ex["text"])
        clean.append(ex)

    # Target size: cycle in more paraphrases by recombining prompt/response pairs.
    if len(clean) < args.target:
        base = list(clean)
        n = 0
        while len(clean) < args.target and n < args.target * 4:
            ex = dict(rng.choice(base))
            if ex["scenario"] == "command":
                if ex["text"] not in seen:
                    seen.add(ex["text"])
                    clean.append(ex)
                n += 1
                continue
            comp = next(c for c in COMPANIONS if c["id"] == ex["speaker"])
            sc = SCENARIOS.get(ex["scenario"], SCENARIOS["combat_start"])
            if ex["scenario"] in SCENARIOS:
                pt = rng.choice(sc["prompts"])
                rt = rng.choice(sc["responses"][comp["id"]])
            else:
                pt, rt = ex["prompt"], ex["response"]
            nx = make_example(rng, ex["scenario"], comp, pt, rt, ex["split"], ex["conversation"],
                              prior=ex["context"], intent=ex["intent"], emotion=ex["emotion"], tags=ex["tags"],
                              scenario_tag=ex.get("scenario_tag"))
            if nx["text"] not in seen and len(nx["text"]) <= 256:
                seen.add(nx["text"])
                clean.append(nx)
            n += 1

    by_split = defaultdict(list)
    for ex in clean:
        by_split[ex["split"]].append(ex)
    # A conversation must not cross splits; verify.
    conv_split = {}
    for ex in clean:
        prev = conv_split.setdefault(ex["conversation"], ex["split"])
        if prev != ex["split"]:
            raise SystemExit(f"conversation {ex['conversation']} crosses splits")

    for split, rows in by_split.items():
        rows.sort(key=lambda e: e["id"])
        with open(os.path.join(args.out, f"{split}.jsonl"), "w", encoding="utf-8", newline="\n") as f:
            for e in rows:
                f.write(json.dumps(e, ensure_ascii=False, sort_keys=True) + "\n")

    manifest = dict(
        seed=args.seed,
        target=args.target,
        total=len(clean),
        splits={k: len(v) for k, v in sorted(by_split.items())},
        scenarios=sorted(SCENARIOS),
        companions=[c["id"] for c in COMPANIONS],
        vocab="TinyStories-98",
        max_chars=256,
    )
    with open(os.path.join(args.out, "manifest.json"), "w", encoding="utf-8") as f:
        json.dump(manifest, f, indent=2, sort_keys=True)
    commands = {k: v for k, v in command_sets.items()}
    with open(os.path.join(args.out, "commands.json"), "w", encoding="utf-8") as f:
        json.dump(commands, f, indent=2, sort_keys=True)
    print(json.dumps(manifest, indent=2, sort_keys=True))


if __name__ == "__main__":
    main()
