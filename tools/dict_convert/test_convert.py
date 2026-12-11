#!/usr/bin/env python3
"""Unit tests for the Chinese helpers in convert_jmdict.py: python3 tools/dict_convert/test_convert.py"""

import json
import os
import sys
import tempfile
import unittest

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))

import convert_jmdict as conv  # noqa: E402


class PinyinMarks(unittest.TestCase):
    def test_tone_placement(self):
        self.assertEqual(conv.pinyin_to_marks("ni3 hao3"), "nǐ hǎo")
        self.assertEqual(conv.pinyin_to_marks("Zhong1 guo2"), "Zhōng guó")
        self.assertEqual(conv.pinyin_to_marks("lu:4"), "lǜ")
        self.assertEqual(conv.pinyin_to_marks("nu:3 er2"), "nǚ ér")
        self.assertEqual(conv.pinyin_to_marks("liu2"), "liú")  # mark on the last of iu
        self.assertEqual(conv.pinyin_to_marks("gui4"), "guì")  # and of ui
        self.assertEqual(conv.pinyin_to_marks("hou4"), "hòu")  # ou takes the o
        self.assertEqual(conv.pinyin_to_marks("xie4"), "xiè")  # e beats i

    def test_neutral_and_passthrough(self):
        self.assertEqual(conv.pinyin_to_marks("ma5"), "ma")
        self.assertEqual(conv.pinyin_to_marks("hua1 r5"), "huār")
        self.assertEqual(conv.pinyin_to_marks("lv4"), "lǜ")
        self.assertEqual(conv.pinyin_to_marks("xx5"), "xx")
        self.assertEqual(conv.pinyin_to_marks("A B C"), "A B C")
        self.assertEqual(conv.pinyin_to_marks("m2"), "m")

    def test_bracketed_gloss(self):
        self.assertEqual(conv.prettify_cedict_gloss("CL:個|个[ge4]"), "CL: 個/个 (gè)")
        self.assertEqual(conv.prettify_cedict_gloss("see 你好[ni3 hao3]"), "see 你好 (nǐ hǎo)")
        self.assertEqual(conv.prettify_cedict_gloss("as in 回來|回来[hui2 lai5]"), "as in 回來/回来 (huí lai)")
        self.assertEqual(conv.prettify_cedict_gloss("a|b 仁, 義|义"), "a|b 仁, 義/义")
        self.assertEqual(conv.prettify_cedict_gloss("對…|对… etc, 237號房間|237号房间"), "對…/对… etc, 237號房間/237号房间")


class Zhuyin(unittest.TestCase):
    def test_syllables(self):
        cases = {
            "ni3": "ㄋㄧˇ", "hao3": "ㄏㄠˇ", "zhong1": "ㄓㄨㄥ", "guo2": "ㄍㄨㄛˊ", "lu:4": "ㄌㄩˋ",
            "ju2": "ㄐㄩˊ", "xue2": "ㄒㄩㄝˊ", "quan2": "ㄑㄩㄢˊ", "jun1": "ㄐㄩㄣ", "shi4": "ㄕˋ",
            "zi3": "ㄗˇ", "yi1": "ㄧ", "wu3": "ㄨˇ", "yu2": "ㄩˊ", "you3": "ㄧㄡˇ", "wei4": "ㄨㄟˋ",
            "ying1": "ㄧㄥ", "yong4": "ㄩㄥˋ", "er2": "ㄦˊ", "a1": "ㄚ", "ma5": "˙ㄇㄚ", "r5": "ㄦ",
            "liu2": "ㄌㄧㄡˊ", "gui4": "ㄍㄨㄟˋ", "lun4": "ㄌㄨㄣˋ", "feng1": "ㄈㄥ", "weng1": "ㄨㄥ",
        }
        for pinyin, expected in cases.items():
            with self.subTest(pinyin=pinyin):
                self.assertEqual(conv.pinyin_syllable_to_zhuyin(pinyin), expected)

    def test_unknown_passthrough(self):
        self.assertEqual(conv.pinyin_syllable_to_zhuyin("xx5"), "xx5")
        self.assertEqual(conv.pinyin_syllable_to_zhuyin("·"), "·")


class Frequency(unittest.TestCase):
    def test_rank_scale(self):
        self.assertEqual(conv.rank_to_priority(1), 255)
        self.assertGreater(conv.rank_to_priority(10), conv.rank_to_priority(100))
        self.assertGreater(conv.rank_to_priority(100000), conv.UNRANKED_PRIORITY)

    def test_count_list_and_graded_list(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            jieba = os.path.join(d, "dict.txt")
            with open(jieba, "w", encoding="utf-8") as f:
                f.write("你好 5000 l\n这 90000 r\n中国 80000 ns\n")
            p = conv.load_frequency(jieba)
            self.assertEqual(p["这"], 255)
            self.assertGreater(p["中国"], p["你好"])

            hsk = os.path.join(d, "hsk30.csv")
            with open(hsk, "w", encoding="utf-8") as f:
                f.write("ID,Simplified,Traditional,Pinyin,Level\n1,这,這,zhè,1\n2,说话,說話,shuō huà,2\n")
            p = conv.load_frequency(hsk)
            self.assertEqual(p["这"], 255)  # row order, not the level column
            self.assertGreater(p["这"], p["说话"])


class Cedict(unittest.TestCase):
    def test_definition(self):
        text = conv.format_definition_cedict("說話", "说话", "shuo1 hua4", ["to speak", "to say"], zhuyin=True)
        self.assertEqual(text, "→ 說話 / 说话\n【shuōhuà ㄕㄨㄛ ㄏㄨㄚˋ】\n• to speak\n\n• to say\n")
        text = conv.format_definition_cedict("你好", "你好", "ni3 hao3", ["hello"], zhuyin=False)
        self.assertEqual(text, "→ 你好\n【nǐhǎo】\n• hello\n")




class CedictExtras(unittest.TestCase):
    def test_proper_noun_detection(self):
        self.assertTrue(conv.is_proper_noun_pinyin("Zhong1 guo2"))
        self.assertTrue(conv.is_proper_noun_pinyin("Bei3 jing1"))
        self.assertFalse(conv.is_proper_noun_pinyin("ni3 hao3"))
        self.assertFalse(conv.is_proper_noun_pinyin("xx5"))

    def test_canto_line_and_level_tag(self):
        m = conv._CEDICT_LINE_RE.match("你好 你好 [ni3 hao3] {nei5 hou2} /hello/")
        self.assertIsNotNone(m)
        self.assertEqual(m.group(4), "nei5 hou2")
        m = conv._CEDICT_LINE_RE.match("三 三 [san1] {saam1} /three/love affair/ # adapted from cc-cedict")
        self.assertEqual((m.group(4), m.group(5)), ("saam1", "three/love affair"))
        text = conv.format_definition_cedict("你好", "你好", "ni3 hao3", ["hello"], False, "nei5 hou2", "HSK 1")
        self.assertEqual(text, "→ 你好\n【nǐhǎo · nei5 hou2】\n[HSK 1]\n• hello\n")

    def test_levels_and_tsv(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            hsk = os.path.join(d, "hsk30.csv")
            with open(hsk, "w", encoding="utf-8") as f:
                f.write("ID,Simplified,Traditional,Pinyin,POS,Level\n1,这,這,zhè,r,1\n2,说话,說話,shuō huà,v,7-9\n")
            levels = conv.load_levels(hsk, "HSK")
            self.assertEqual(levels["这"], "HSK 1")
            self.assertEqual(levels["這"], "HSK 1")
            self.assertEqual(levels["說話"], "HSK 7-9")
            tsv = os.path.join(d, "grammar.tsv")
            with open(tsv, "w", encoding="utf-8") as f:
                f.write("# comment\n把\tdisposal construction\\nS + 把 + O + V\tHSK 3\n\n")
            records = conv.convert_tsv(tsv)
            self.assertEqual(len(records), 1)
            self.assertEqual(records[0][0], "把".encode("utf-8"))
            self.assertEqual(records[0][1].decode("utf-8"), "disposal construction\nS + 把 + O + V\nHSK 3")


class Examples(unittest.TestCase):
    def test_pairs_attach_to_multi_character_words(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            pairs = os.path.join(d, "pairs.tsv")
            with open(pairs, "w", encoding="utf-8") as f:
                f.write("1\t我在中国说话。\t2\tI speak in China.\n")
                f.write("3\t" + "很" * 50 + "\t4\ttoo long\n")
                f.write("5\t你好。\t6\tHello.\n")
            loaded = conv.load_sentence_pairs(pairs)
            self.assertEqual(len(loaded), 2)
            forms = {"中国": 0, "中國": 0, "说话": 1, "說話": 1, "的": 2, "你好": 3}
            ex = conv.attach_examples(loaded, forms, 4)
            self.assertEqual(ex[0], [("我在中国说话。", "I speak in China.")])
            self.assertEqual(ex[1], [("我在中国说话。", "I speak in China.")])
            self.assertEqual(ex[2], [])  # single characters get none
            self.assertEqual(ex[3], [("你好。", "Hello.")])
            text = conv.format_definition_cedict("中國", "中国", "Zhong1 guo2", ["China"], False, examples=ex[0])
            self.assertTrue(text.endswith("China\n\n例句 · EXAMPLES\n我在中国说话。\nI speak in China."), text)
            simp = conv.format_definition_cedict("中國", "中国", "Zhong1 guo2", ["China"], False,
                                                 simplified_first=True)
            self.assertTrue(simp.startswith("→ 中国 / 中國\n【Zhōngguó】\n"), simp)


class PinyinWords(unittest.TestCase):
    def test_join(self):
        self.assertEqual(conv.join_pinyin_words("Zhōng guó"), "Zhōngguó")
        self.assertEqual(conv.join_pinyin_words("Xī ān"), "Xī'ān")
        self.assertEqual(conv.join_pinyin_words("Běi jīng Dà xué"), "Běijīng Dàxué")
        self.assertEqual(conv.join_pinyin_words("yī gè , liǎng gè"), "yīgè , liǎnggè")


class ScriptFilters(unittest.TestCase):
    def test_sentence_script(self):
        self.assertEqual(conv.sentence_script("这是说话"), "simplified")
        self.assertEqual(conv.sentence_script("這是說話"), "traditional")
        self.assertEqual(conv.sentence_script("人山人海"), "any")

    def test_level_from_row_id(self):
        import tempfile
        with tempfile.TemporaryDirectory() as d:
            tocfl = os.path.join(d, "tocfl.csv")
            with open(tocfl, "w", encoding="utf-8") as f:
                f.write("ID,Traditional,Simplified,Pinyin,POS,Variants\nL0-1001,我,我,wǒ,N,\nL3-0012,說話,说话,shuō huà,V,\n")
            levels = conv.load_levels(tocfl, "TOCFL")
            self.assertEqual(levels["我"], "TOCFL Novice")
            self.assertEqual(levels["说话"], "TOCFL 3")


class ListParsing(unittest.TestCase):
    def test_variant_cells_and_id_columns(self):
        import tempfile, os
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "levels.csv")
            with open(path, "w", encoding="utf-8") as f:
                f.write("ID,Traditional,Simplified,Level\n2,你/妳,你,1\n3,爸爸|爸,爸爸,7-9\n")
            levels = conv.load_levels(path, "HSK")
            self.assertEqual(levels["妳"], "HSK 1")
            self.assertEqual(levels["爸"], "HSK 7-9")
            # The level column, not a row id or a web number, and never a count.
            priorities = conv.load_frequency(path)
            self.assertGreater(priorities["你"], priorities["爸爸"])

    def test_twin_rank_takes_the_larger(self):
        records = [("說".encode(), b"", 100, 0), ("说".encode(), b"", 100, 0), ("貓".encode(), b"", 100, 0)]
        out = conv.apply_frequency(records, {"说": 219, "說": 102, "猫": 150}, {"說": "说", "说": "說", "貓": "猫"})
        self.assertEqual([p for _, _, p, _ in out], [219, 219, 150])


    def test_a_shared_simplified_rank_is_split(self):
        records = [("乾".encode(), b"", 100, 0), ("幹".encode(), b"", 100, 0)]
        out = conv.apply_frequency(records, {"干": 219}, {"乾": "干", "幹": "干"}, {"乾": 3, "幹": 3})
        self.assertEqual([p for _, _, p, _ in out], [206, 206])


class CedictEntries(unittest.TestCase):
    def _convert(self, text, **kw):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "cedict.txt")
            with open(path, "w", encoding="utf-8") as f:
                f.write(text)
            return conv.convert_cedict(path, **kw)

    def test_everyday_entry_before_the_surname(self):
        records, _ = self._convert("周 周 [Zhou1] /surname Zhou/\n周 周 [zhou1] /week/cycle/\n")
        defs = [d.decode() for h, d, *_ in records if h == "周".encode()]
        self.assertEqual(len(defs), 2)
        self.assertIn("week", defs[0])

    def test_an_entry_repeated_by_a_later_input_is_dropped(self):
        seen = {}
        canto, _ = self._convert("你好 你好 [ni3 hao3] {nei5 hou2} /hello/ # adapted from cc-cedict\n", seen=seen)
        cedict, _ = self._convert("你好 你好 [ni3 hao3] /hello/\n好 好 [hao3] /good/\n", seen=seen)
        self.assertEqual(len(canto), 1)
        self.assertEqual([h.decode() for h, *_ in cedict], ["好"])

    def test_the_cantonese_copy_survives_either_order(self):
        seen = {}
        self._convert("你好 你好 [ni3 hao3] /hello/\n", seen=seen)
        canto, _ = self._convert("你好 你好 [ni3 hao3] {nei5 hou2} /hello/\n", seen=seen)
        self.assertEqual(len(canto), 1)
        self.assertIn("nei5 hou2", canto[0][1].decode())

    def test_shared_simplified_forms_count_across_inputs(self):
        trads_of = {}
        self._convert("乾 干 [gan1] /dry/\n", trads_of=trads_of, seen={})
        self._convert("幹 干 [gan4] /to do/\n干 干 [gan1] /shield/\n", trads_of=trads_of, seen={})
        self.assertEqual(conv.shared_simplified_counts(trads_of), {"乾": 3, "幹": 3, "干": 3})

    def test_cross_references_with_middle_dot_and_comma(self):
        self.assertEqual(conv.prettify_cedict_gloss("see 馬克·吐溫|马克·吐温[Ma3 ke4 · Tu3 wen1]"),
                         "see 馬克·吐溫/马克·吐温 (Mǎ kè · Tǔ wēn)")
        self.assertEqual(conv.prettify_cedict_gloss("also pr. [shi4, shi5]"), "also pr.  (shì, shi)")


class ThirdPass(unittest.TestCase):
    def test_common_nouns_stay_vocabulary(self):
        self.assertFalse(conv.is_proper_noun_pinyin("Xing1 qi1 liu4", ["Saturday"]))
        self.assertFalse(conv.is_proper_noun_pinyin("Yi1 yue4", ["January"]))
        self.assertFalse(conv.is_proper_noun_pinyin("Mei3 guo2 ren2", ["American person"]))
        self.assertTrue(conv.is_proper_noun_pinyin("Bei3 jing1", ["Beijing, capital of China"]))
        self.assertTrue(conv.is_proper_noun_pinyin(
            "Bei3 jing1", ["Beijing municipality, capital of the People's Republic of China (short name 京[Jing1])"]))
        self.assertFalse(conv.is_proper_noun_pinyin("Zang4 zu2", ["Tibetan people"]))

    def test_monolingual_entry_follows_its_name(self):
        china = ("中國".encode(), b"China", 100, 0)
        china_moe = ("中國".encode(), "上古時代".encode(), 90, 0)
        good = ("好".encode(), b"good", 100, 0)
        good_moe = ("好".encode(), "美".encode(), 90, 0)
        kept, names = conv.keep_names_together([good, good_moe, china_moe], [china], {good[0]})
        self.assertEqual(kept, [good, good_moe])
        self.assertEqual(names, [china, china_moe])

    def test_gloss_split_keeps_slashes_inside_parentheses(self):
        self.assertEqual(conv.split_cedict_glosses("to speak/to say"), ["to speak", "to say"])
        self.assertEqual(conv.split_cedict_glosses("(phrase / adverb / noun) no, not."),
                         ["(phrase / adverb / noun) no, not."])
        self.assertEqual(conv.split_cedict_glosses("a) stray/next"), ["a) stray", "next"])

    def test_unrenderable_examples_are_dropped(self):
        import tempfile, os
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "pairs.tsv")
            with open(path, "w", encoding="utf-8") as f:
                f.write("我喜欢Tatoeba。\tI like Tatoeba.\n我喜欢你。\tI like you.\n3. 我来了。\tI came.\n")
            self.assertEqual(conv.load_sentence_pairs(path), [("我喜欢你。", "I like you.")])

    def test_moe_heteronyms_become_separate_records(self):
        entry = {"title": "好", "heteronyms": [
            {"bopomofo": "ㄏㄠˇ", "pinyin": "hǎo", "definitions": [{"type": "形", "def": "美、善。"}]},
            {"bopomofo": "ㄏㄠˋ", "pinyin": "hào", "definitions": [{"type": "動", "def": "愛、喜愛。"}]}]}
        texts = conv.format_definitions_moedict(entry)
        self.assertEqual(len(texts), 2)
        self.assertTrue(texts[1].startswith("【hào ㄏㄠˋ】"))


class Furigana(unittest.TestCase):
    def test_anki_string(self):
        f = conv.furigana_to_anki
        self.assertEqual(f([{"ruby": "木", "rt": "こ"}, {"ruby": "漏", "rt": "も"}, {"ruby": "れ"},
                            {"ruby": "日", "rt": "び"}]), "木[こ]漏[も]れ 日[び]")
        self.assertEqual(f([{"ruby": "今日", "rt": "きょう"}]), "今日[きょう]")
        self.assertEqual(f([{"ruby": "お"}, {"ruby": "茶", "rt": "ちゃ"}]), "お 茶[ちゃ]")
        self.assertEqual(f([{"ruby": "食", "rt": "た"}, {"ruby": "べる"}]), "食[た]べる")

    def test_anki_string_skips(self):
        self.assertEqual(conv.furigana_to_anki([{"ruby": "ある"}]), "")
        self.assertEqual(conv.furigana_to_anki([]), "")
        self.assertEqual(conv.furigana_to_anki([{"ruby": "｝"}, {"ruby": "日", "rt": "ひ"}]), "")

    def test_load_with_bom(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "f.json")
            with open(path, "w", encoding="utf-8-sig") as f:
                f.write('[{"text":"今日","reading":"きょう","furigana":[{"ruby":"今日","rt":"きょう"}]},'
                        '{"text":"ある","reading":"ある","furigana":[{"ruby":"ある"}]}]')
            self.assertEqual(conv.load_furigana(path), {("今日", "きょう"): "今日[きょう]"})

    def test_jmdict_per_kanji_reading_line(self):
        entry = {"kanji": [{"text": "今日"}, {"text": "本日"}],
                 "kana": [{"text": "きょう", "appliesToKanji": ["今日"]},
                          {"text": "こんにち", "appliesToKanji": ["*"]}],
                 "sense": [{"gloss": [{"text": "today"}]}]}
        furigana = {("今日", "きょう"): "今日[きょう]"}
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "jmdict.json")
            with open(path, "w", encoding="utf-8") as f:
                json.dump({"words": [entry]}, f)
            records = {r[0].decode(): r[1].decode() for r in conv.convert_jmdict(path, furigana)}
        self.assertEqual(records["今日"], "【きょう、こんにち】｛今日[きょう]｝\ntoday")
        self.assertEqual(records["本日"], "【きょう、こんにち】\ntoday")
        self.assertEqual(records["きょう"], "【きょう、こんにち】\ntoday")

    def test_yomitan_reading_line(self):
        self.assertEqual(conv.format_definition_yomitan("今日", "きょう", ["today"], "今日[きょう]"),
                         "【きょう】｛今日[きょう]｝\n\ntoday")
        self.assertEqual(conv.format_definition_yomitan("今日", "きょう", ["today"]), "【きょう】\n\ntoday")

class YomitanMonolingual(unittest.TestCase):
    # Shaped like 大辞林: a 見出部 heading, a part of speech, then one 語義G block per sense.
    DEFS = [{"type": "structured-content", "content": [
        {"tag": "span", "data": {"name": "見出部"}, "content": ["あい", "【愛】"]},
        {"tag": "div", "data": {"name": "解説部"}, "content": [
            {"tag": "span", "data": {"name": "品詞G"}, "content": "（名）"},
            {"tag": "div", "data": {"name": "語義G"}, "content": [
                {"tag": "span", "data": {"name": "語義Gnum"}, "content": "①"},
                {"tag": "span", "data": {"name": "語釈"}, "content": "大切に思う心。"},
                {"tag": "div", "data": {"name": "用例"}, "content": [
                    "「", {"tag": "span", "data": {"name": "見出相当部"}, "content": "━"}, "を注ぐ」"]},
                {"tag": "div", "data": {"name": "副義"}, "content": [
                    {"tag": "span", "data": {"name": "副義num"}, "content": "㋐"},
                    {"tag": "span", "data": {"name": "語釈"}, "content": "恋。→【恋】"}]},
            ]},
        ]},
    ]}]

    def test_parts_map_to_device_layout(self):
        text = conv.format_definition_yomitan("愛", "あい", self.DEFS)
        self.assertEqual(text, "【あい】\n\n[名]\n• 大切に思う心。\n「〜を注ぐ」\n• ㋐ 恋。→〖恋〗")

    def test_only_reading_line_keeps_lenticular_brackets(self):
        text = conv.format_definition_yomitan("愛", "あい", ["あい【愛】心"])
        self.assertEqual(text, "【あい】\n\nあい〖愛〗心")


class ImageLabels(unittest.TestCase):
    def text(self, path, **extra):
        return conv.flatten_structured_content({"type": "image", "path": path, **extra})

    def test_label_icons_become_text(self):
        self.assertEqual(self.text("shinsenkoku10/svg/名-rect.svg"), "〔名〕")
        self.assertEqual(self.text("smk8/文法-red.svg"), "〔文法〕")
        self.assertEqual(self.text("daijirin2/二-fill.svg"), "②")
        self.assertEqual(self.text("sankoku8/red_（.svg"), "（")

    def test_pictures_and_codes_are_dropped(self):
        self.assertEqual(self.text("media/S00001.jpg"), "")
        self.assertEqual(self.text("meikyo2/B92D.png"), "")
        self.assertEqual(self.text("sankoku8/svg-accent/アクセント.svg"), "")

    def test_alt_text_wins(self):
        self.assertEqual(self.text("meikyo2/B92D.png", alt="↔"), "↔")


class MarkupCleanup(unittest.TestCase):
    def test_long_related_list_shortened(self):
        line = "・関連記事: " + "・".join(str(n) for n in range(15))
        self.assertEqual(conv._clean_markup(line), "・関連記事: 0・1・2・3・4・5・6・7・8・9・10・11 …（他3件）")

    def test_headword_echo_dropped(self):
        self.assertEqual(conv._drop_headword_echo("【いぬ】\n\nいぬ〖犬〗\n① dog", "犬"), "【いぬ】\n\n① dog")
        self.assertEqual(conv._drop_headword_echo("【いぬ】\n\nいぬ〖犬・狗〗\n① dog", "犬"), "【いぬ】\n\n〖犬・狗〗\n① dog")
        self.assertEqual(conv._drop_headword_echo("【いぬ】\n\nけん〖犬〗\n① dog", "犬"), "【いぬ】\n\nけん〖犬〗\n① dog")

    def test_korean_homographs_merge(self):
        import tempfile, struct
        recs = [("먹다".encode(), "【먹따】\n〔동사〕\n먹다 \n귀가 먹다".encode(), 1, 0),
                ("먹다".encode(), "【먹따】\n〔동사〕\n★★★ 먹다\n1. 먹다".encode(), 2, 0)]
        with tempfile.TemporaryDirectory() as d:
            conv.write_stardict(recs, d + "/k", "K")
            body = open(d + "/k/k.dict", encoding="utf-8").read()
        self.assertEqual(body, "① [먹따] 〔동사〕\n귀가 먹다\n② [먹따] 〔동사〕 ★★★\n1. 먹다")

    def test_yomitan_cedict_line(self):
        self.assertEqual(conv._clean_markup("【衬衫】 【襯衫】 [3304] shirt/blouse"), "• shirt\n• blouse")
        self.assertEqual(conv._clean_markup("【衬衫】 【襯衫】 (襯衫,衬衫)\n1.單上衣"), "\n1.單上衣")
        self.assertEqual(conv._clean_markup("【中】 【中】 [9] middle"), "• middle")

    def test_table_rows_become_lines(self):
        node = {"tag": "table", "content": [
            {"tag": "tr", "content": [{"tag": "th", "content": "類句"}, {"tag": "td", "content": "馬の耳に念仏"}]},
            {"tag": "tr", "content": {"tag": "td", "content": "豚に真珠"}}]}
        self.assertEqual(conv.flatten_structured_content(node).strip(), "類句：馬の耳に念仏\n豚に真珠")

    def test_antonyms_become_note_lines(self):
        def jitendex(word, number, glosses):
            return {"tag": "div", "data": {"content": "antonym", "class": "extra-box"}, "content": [
                {"tag": "span", "data": {"content": "reference-label"}, "content": "Antonym"},
                {"tag": "span", "content": [{"tag": "a", "content": word}, number]},
                {"tag": "span", "data": {"content": "xref-glossary"}, "content": glosses}]}
        node = {"tag": "div", "content": [jitendex("一般", "②", " ordinary; common"),
                                          jitendex("普遍", "", "universal; general")]}
        self.assertEqual([line for line in conv.flatten_structured_content(node).split("\n") if line],
                         ["↔ 一般② ordinary; common", "↔ 普遍 universal; general"])
        listed = {"tag": "ul", "data": {"content": "antonyms"}, "content": [{"tag": "li", "content": [
            "antonym: ", {"tag": "a", "content": "攻撃"},
            {"tag": "span", "data": {"content": "refGlosses"}, "content": " 1. attack"}]}]}
        self.assertEqual(conv.flatten_structured_content(listed).strip(), "↔ 攻撃 1. attack")

    def test_explanation_ends_before_example(self):
        node = {"tag": "div", "content": [
            {"tag": "div", "data": {"content": "info-gloss", "class": "extra-box"}, "content": [
                {"tag": "div", "data": {"content": "info-gloss-label", "class": "extra-label"}, "content": "Explanation"},
                {"tag": "div", "data": {"content": "info-gloss-content", "class": "extra-content"}, "content": "polite greeting"}]},
            "彼女は挨拶した。"]}
        lines = [l for l in conv.flatten_structured_content(node).split("\n") if l.strip()]
        self.assertEqual(lines[0].strip(), "→ polite greeting")
        self.assertEqual(lines[1].strip(), "彼女は挨拶した。")

    def test_jitendex_senses_keep_their_layout(self):
        node = {"tag": "ul", "lang": "ja", "data": {"content": "sense-groups"}, "content": [
            {"tag": "li", "data": {"content": "sense-group"}, "content": [
                {"tag": "span", "data": {"class": "tag", "content": "part-of-speech-info"}, "content": "noun"},
                {"tag": "ol", "content": [{"tag": "li", "data": {"content": "sense"}, "content": [
                    {"tag": "ul", "data": {"content": "glossary"}, "content": [
                        {"tag": "li", "content": "greeting"}, {"tag": "li", "content": "salute"}]},
                    {"tag": "div", "data": {"content": "example-sentence-a"}, "content": "彼女は挨拶した。"}]}]}]}]}
        lines = [l.strip() for l in conv.flatten_structured_content(node).split("\n") if l.strip()]
        self.assertEqual(lines, ["[noun]", "• greeting", "• salute", "彼女は挨拶した。"])

    def test_jitendex_attribution_names_sources(self):
        node = {"tag": "div", "data": {"content": "attribution"}, "content": [
            {"tag": "a", "href": "https://www.edrdg.org/jmwsgi/entr.py", "content": "JMdict"}, " | Tatoeba ",
            {"tag": "a", "href": "https://tatoeba.org/en/sentences/show/1", "content": "[1]"}]}
        self.assertEqual(conv.flatten_structured_content(node).strip(), "JMdict | Tatoeba [1]")

    def test_glued_bullet_starts_line(self):
        self.assertEqual(conv._clean_markup("・違い• 本文\n• gloss"), "・違い\n本文\n• gloss")

    def test_part_numeral_dropped(self):
        self.assertEqual(conv._clean_markup("一[2]\n[名]\n二\n"), "\n[名]\n\n")

    def test_dingbat_digits_become_circled(self):
        self.assertEqual(conv._clean_markup("❶ わたし ❿ ➀"), "① わたし ⑩ ①")

    def test_japanese_list_keeps_its_lines(self):
        node = {"tag": "ul", "content": [{"tag": "li", "content": "駅 ▽最寄りの駅"}, {"tag": "li", "content": "停車場"}]}
        self.assertEqual(conv._flatten_list(node), "\n・駅 ▽最寄りの駅\n・停車場\n")

    def test_emoji_heading_becomes_square(self):
        self.assertEqual(conv._clean_markup("📚使い方\n本文🔗"), "■ 使い方\n本文")

    def test_short_title_drops_open_bracket(self):
        self.assertEqual(conv._short_title("違いがわかる事典 (chigai.site, 2024)"), "違いがわかる事典")
        self.assertEqual(conv._short_title("JMdict (English)"), "JMdict (English)")

    def test_sentence_translation_list_is_examples(self):
        node = {"tag": "ul", "content": [{"tag": "li", "content": "犬がほえる"}, {"tag": "li", "content": "A dog barks."}]}
        self.assertEqual(conv._flatten_list(node), "\n犬がほえる\nA dog barks.\n")
        glosses = {"tag": "ul", "content": [{"tag": "li", "content": "dog"}, {"tag": "li", "content": "hound"}]}
        self.assertEqual(conv._flatten_list(glosses), "\n• dog\n• hound\n")

    def test_pitch_keeps_source_line_first(self):
        rec = [(b"\xe7\x8a\xac", (conv.SOURCE_MARKER + "Wadoku\n【いぬ】\nHund").encode("utf-8"), 0, 0)]
        out = conv.apply_pitch(rec, {("犬", "いぬ"): [2]})
        self.assertEqual(out[0][1].decode("utf-8"), conv.SOURCE_MARKER + "Wadoku\n【いぬ】｟2｠\nHund")

    def test_kanjium_pitch_list(self):
        rows = "\ufeff犬\tいぬ\t2\n橋\tきょう\t1\n橋\tはし\t2\nかさかさ\t\t(副)1,(形動)0\n２つ\tふたつ\t(副)0,(名)3\n雨\tあめ\t-\n"
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "accents.txt")
            with open(path, "w", encoding="utf-8") as f:
                f.write(rows)
            pitch = conv.load_pitch(path)
        self.assertEqual(pitch[("犬", "いぬ")], [2])
        self.assertEqual(pitch[("橋", "はし")], [2])
        self.assertEqual(pitch[("橋", "")], [1, 2])  # every reading's downsteps, in file order
        self.assertNotIn(("雨", "あめ"), pitch)  # no digits: leaves the word to a later --pitch file
        self.assertEqual(pitch[("かさかさ", "かさかさ")], [1, 0])  # no reading: the word is kana
        self.assertEqual(pitch[("２つ", "ふたつ")], [0, 3])

    def test_pitch_matches_other_kana_script(self):
        rec = [
            ("塩化ナトリウム".encode(), "【えんかナトリウム】\nsalt".encode(), 0, 0),
            ("です".encode(), "copula".encode(), 0, 0),
            ("カキ".encode(), "oyster".encode(), 0, 0),
            ("です".encode(), "【です】\ncopula".encode(), 0, 0),
        ]
        pitch = {("塩化ナトリウム", "えんかなとりうむ"): [5], ("デス", "デス"): [1], ("カキ", "カキ"): [1], ("かき", "かき"): [0]}
        out = [r[1].decode() for r in conv.apply_pitch(rec, pitch)]
        self.assertEqual(out[0], "【えんかナトリウム】｟5｠\nsalt")
        self.assertEqual(out[1], "copula")  # a kana word in the other script is a different word
        self.assertEqual(out[2], "【カキ】｟1｠\noyster")
        self.assertEqual(out[3], "【です】\ncopula")  # the same with a reading line (JMdict JSON input)

    def test_second_pitch_file_fills_gaps(self):
        with tempfile.TemporaryDirectory() as d:
            first, second = os.path.join(d, "a.txt"), os.path.join(d, "b.txt")
            with open(first, "w", encoding="utf-8") as f:
                f.write("犬\tいぬ\t2\n雨\tあめ\t-\n")
            with open(second, "w", encoding="utf-8") as f:
                f.write("犬\tいぬ\t0\n雨\tあめ\t1\n")
            pitch = conv.load_pitches([first, second])
        self.assertEqual(pitch[("犬", "いぬ")], [2])
        self.assertEqual(pitch[("雨", "あめ")], [1])

    def test_pitch_zip_and_empty_file(self):
        import contextlib
        import io
        import zipfile

        with tempfile.TemporaryDirectory() as d:
            zpath = os.path.join(d, "nhk.zip")
            with zipfile.ZipFile(zpath, "w") as z:
                z.writestr("term_meta_bank_1.json", json.dumps([["犬", "pitch", {"reading": "いぬ", "pitches": [{"position": 2}]}]]))
            self.assertEqual(conv.load_pitch(zpath)[("犬", "いぬ")], [2])
            empty = os.path.join(d, "empty.txt")
            with open(empty, "w", encoding="utf-8") as f:
                f.write("not a pitch list\n")
            err = io.StringIO()
            with contextlib.redirect_stderr(err):
                self.assertEqual(conv.load_pitch(empty), {})
            self.assertIn("no pitch readings", err.getvalue())

    PARTNER_ROWS = (
        "# Word partners from Japanese Wikipedia (CC BY-SA 4.0)\n"
        "# head\thead_form\tparticle\ttail\ttail_form\tkind\tcount\tscore\n"
        "雨\t雨\tが\t降る\t降る\tnpv\t1266\t11.336\n"
        "雨\t雨\tに\t濡れる\t濡れる\tnpv\t125\t8.539\n"
        "激しい\t激しい\t\t雨\t雨\tan\t221\t7.659\n"
        "雨\t雨\tが\t降る\t降る\tnpv\t9\t1.0\n"
        "冷たい\t冷たい\t\t雨\t雨\tan\t44\t6.863\n"
        "道\tみち\tを\t因る\tよる\tnpv\t5\t2.0\n"
    )

    def _partners(self):
        with tempfile.TemporaryDirectory() as d:
            path = os.path.join(d, "partners.tsv")
            with open(path, "w", encoding="utf-8") as f:
                f.write(self.PARTNER_ROWS)
            return conv.load_partners(path)

    def test_partners_top_three_by_score(self):
        partners, kana_partners = self._partners()
        self.assertEqual(partners["雨"], ["が降る", "に濡れる", "激しい"])  # dedupe, score order, top 3
        self.assertEqual(partners["降る"], ["雨が"])  # tail match: head form + particle
        self.assertEqual(partners["激しい"], ["雨"])  # adjective-noun row: no particle
        self.assertEqual(partners["因る"], ["みちを"])
        self.assertNotIn("よる", partners)  # a kana form of a kanji lemma is kept apart
        self.assertEqual(kana_partners["よる"], ["みちを"])
        self.assertNotIn("# head", partners)

    def test_partners_line_before_source_line(self):
        sc = {"type": "structured-content", "content": [
            {"tag": "ul", "content": [{"tag": "li", "content": "rain"}, {"tag": "li", "content": "rainy day"}]},
            {"tag": "div", "data": {"content": "attribution"}, "content": "JMdict | Tatoeba"}]}
        text = conv.format_definition_yomitan("雨", "あめ", [sc])
        self.assertEqual(text, "【あめ】\n\n• rain\n• rainy day\n\nJMdict | Tatoeba")
        out = conv.apply_partners([("雨".encode(), text.encode(), 0, 0)], {"雨": ["が降る", "激しい"]})
        self.assertEqual(out[0][1].decode(),
                         "【あめ】\n\n• rain\n• rainy day\n→ Often with: が降る · 激しい\n\nJMdict | Tatoeba")

    def test_partners_line_last_without_source_line(self):
        text = conv.format_definition_jmdict({"kana": [{"text": "あめ"}], "sense": [{"gloss": [{"text": "rain"}]}]})
        out = conv.apply_partners([("雨".encode(), text.encode(), 0, 0)], {"雨": ["が降る"]})
        self.assertEqual(out[0][1].decode(), "【あめ】\nrain\n→ Often with: が降る")

    def test_partners_no_blank_line_after_trailing_newline(self):
        out = conv.apply_partners([("雨".encode(), "【あめ】\nrain\n".encode(), 0, 0)], {"雨": ["が降る"]})
        self.assertEqual(out[0][1].decode(), "【あめ】\nrain\n→ Often with: が降る")

    def test_partners_keep_source_marker_first(self):
        text = conv.SOURCE_MARKER + "Jitendex\n【あめ】\nrain"
        out = conv.apply_partners([("雨".encode(), text.encode(), 0, 0)], {"雨": ["が降る"]})
        self.assertEqual(out[0][1].decode(), conv.SOURCE_MARKER + "Jitendex\n【あめ】\nrain\n→ Often with: が降る")

    def test_partners_skip_reading_records(self):
        rec = [("あめ".encode(), "【あめ】\nrain".encode(), 0, conv.POS_READING)]
        self.assertEqual(conv.apply_partners(rec, {"あめ": ["が降る"]}), rec)

    def test_partners_shared_form_not_merged(self):
        # する is the form of both 擦る (墨をする) and 為る; only the lemmas get partners.
        rows = "墨\tすみ\tを\t擦る\tする\tnpv\t9\t7.0\n中心\t中心\tと\t為る\tする\tnpv\t9\t6.1\n"
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "p.tsv")
            with open(path, "w", encoding="utf-8") as f:
                f.write(rows)
            partners, kana_partners = conv.load_partners(path)
        self.assertNotIn("する", partners)
        self.assertNotIn("する", kana_partners)
        self.assertEqual(partners["為る"], ["中心と"])
        self.assertEqual(kana_partners["すみ"], ["をする"])

    def test_partners_kana_form_needs_kana_tag(self):
        # かい is the written form of 甲斐 in the TSV; the particle かい must not get 甲斐's partners.
        kana = {"かい": ["を奏する"], "うさぎ": ["を飼う"]}
        recs = [
            ("かい".encode(), "[particle]\n• yes?".encode(), 255, 0),
            ("うさぎ".encode(), "[noun] [kana]\n• rabbit".encode(), 255, 0),
        ]
        out = conv.apply_partners(recs, {}, kana)
        self.assertEqual([("Often with" in d.decode()) for _, d, _, _ in out], [False, True])

    def test_partners_kana_variant_and_merge(self):
        # アイデア is a katakana form of アイディア: a normal match. うさぎ is a lemma and also the kana
        # form of 兎; usually-kana entries get both, others only the lemma's own partners.
        rows = ("話\t話\tを\tアイディア\tアイデア\tnpv\t5\t3.0\n"
                "籠\t籠\tに\tうさぎ\tウサギ\tnpv\t5\t2.0\n"
                "白い\t白い\t\t兎\tうさぎ\tan\t5\t4.0\n")
        with tempfile.TemporaryDirectory() as tmp:
            path = os.path.join(tmp, "p.tsv")
            with open(path, "w", encoding="utf-8") as f:
                f.write(rows)
            partners, kana_partners = conv.load_partners(path)
        self.assertEqual(partners["アイデア"], ["話を"])
        self.assertEqual(partners["うさぎ"], ["籠に"])
        self.assertEqual(kana_partners["うさぎ"], ["白い", "籠に"])
        recs = [
            ("うさぎ".encode(), "[noun]\n• rabbit".encode(), 255, 0),
            ("うさぎ".encode(), "[noun] [kana]\n• rabbit".encode(), 255, 0),
            ("アイデア".encode(), "[noun] [kana]\n• idea".encode(), 255, 0),
        ]
        out = [d.decode().rsplit("\n", 1)[1] for _, d, _, _ in conv.apply_partners(recs, partners, kana_partners)]
        self.assertEqual(out, ["→ Often with: 籠に", "→ Often with: 白い · 籠に", "→ Often with: 話を"])

    def test_partners_only_top_priority_records(self):
        # 降る: ふる (255) gets the line, くだる (227) does not; がん's top record is a reading record.
        recs = [
            ("降る".encode(), "【くだる】\nto descend".encode(), 227, 0x2),
            ("降る".encode(), "【ふる】\nto fall".encode(), 255, 0x2),
            ("がん".encode(), "【がん】\nwith a thump".encode(), 128, 0x20),
            ("がん".encode(), "【がん】\ncancer".encode(), 255, 0x20 | conv.POS_READING),
        ]
        out = conv.apply_partners(recs, {"降る": ["雨が"], "がん": ["を患う"]})
        self.assertEqual([("Often with" in d.decode()) for _, d, _, _ in out], [False, True, False, False])

    def test_cross_reference_number_dropped(self):
        self.assertEqual(conv._clean_markup("{百均（ひゃっきん）:81491}"), "百均（ひゃっきん）")

    def test_braced_reading_becomes_parentheses(self):
        self.assertEqual(conv._clean_markup("莫連{ばくれん}には"), "莫連（ばくれん）には")
        self.assertEqual(conv._clean_markup("の{ように/ような}"), "の{ように/ような}")

    def test_html_ruby_keeps_base_text(self):
        self.assertEqual(conv._clean_markup("〈<ruby>目<rt>もく</rt>的<rt>てき</rt></ruby>〉"), "〈目的〉")

    def test_angle_bracket_prose_stays(self):
        self.assertEqual(conv._clean_markup("<asymmetric digital subscriber line から>"),
                         "<asymmetric digital subscriber line から>")

    def test_placeholders_and_ads(self):
        self.assertEqual(conv._clean_markup("〖<unencoded>〗"), "〖〓〗")
        self.assertEqual(conv._clean_markup("{{w_48707}}arām"), "〓arām")
        self.assertEqual(conv._clean_markup("a\n(adsbygoogle = window.adsbygoogle || []).push({});\nb"), "a\nb")


if __name__ == "__main__":
    unittest.main()
