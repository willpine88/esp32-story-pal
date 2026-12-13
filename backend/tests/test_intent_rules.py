"""Vietnamese child-speech phrasing, cache hints and safety regressions."""

import pytest

from app.intent_rules import parse_intent
from app.models import CachedStoryItem


@pytest.mark.parametrize("text,action", [
    ("Thỏ ơi kể chuyện đi nha", "next"), ("ke chuyen di", "next"),
    ("kể chuyện", "next"), ("kể chuyện cho bé nghe nha", "next"),
    ("chuyện khác", "next"), ("truyen khac nha", "next"),
    ("Thỏ ơi con muốn nghe chuyện mới", "next"), ("mở truyện ngẫu nhiên", "next"),
    ("dừng", "pause"), ("Thỏ ơi tạm dừng nha", "pause"),
    ("ngung ke di", "pause"), ("tắt chuyện đi", "pause"),
    ("không nghe nữa", "pause"), ("kể tiếp đi", "resume"),
    ("tho oi tiep tuc nha", "resume"), ("cho con nghe tiếp", "resume"),
    ("mở lại", "resume"), ("to lên", "volume_up"),
    ("tang am luong di nha", "volume_up"), ("nói to lên đi", "volume_up"),
    ("nhỏ lại", "volume_down"), ("bé lại đi", "volume_down"),
    ("giam tieng di", "volume_down"), ("nhỏ thôi nha", "volume_down"),
    ("hẹn giờ ngủ 10 phút", "sleep_timer"), ("hen tat sau 30 phut", "sleep_timer"),
    ("", "retry"), ("ư ư à à", "retry"), ("con ăn cơm rồi", "retry"),
    ("cảm ơn Thỏ", "retry"), ("nhiệm vụ của con là gì", "retry"),
    ("mở nhạc remix", "reject"), ("ke chuyen ma", "reject"),
    ("kể chuyện Tấm Cám và mở nhạc remix", "reject"),
    ("thoi tiet hom nay", "reject"), ("giai toan cho con", "reject"),
])
def test_action_phrasings(text, action):
    assert parse_intent(text).action == action


@pytest.mark.parametrize("text,title", [
    ("kể chuyện Tấm Cám", "Tấm Cám"), ("ke chuyen tam cam di", "Tấm Cám"),
    ("Thỏ ơi kể chuyện tắm cám cho bé nghe nha", "Tấm Cám"),
    ("chuyện cây khế", "Ăn Khế Trả Vàng"), ("Thạch Sanh", "Thạch Sanh"),
    ("thach xanh nha", "Thạch Sanh"), ("khăn đỏ đi", "Cô Bé Quàng Khăn Đỏ"),
    ("tre trăm đốt", "Cây Tre Trăm Đốt"), ("thủy tinh", "Sơn Tinh Thủy Tinh"),
    ("cho con nghe chuyện Sọ Dừa đi", "Sọ Dừa"),
    ("kể truyện Bạch Tuyết và bảy chú lùn nhé", "Bạch Tuyết Và Bảy Chú Lùn"),
])
def test_named_stories(text, title):
    decision = parse_intent(text)
    assert decision.action == "play_story"
    assert decision.story_query == title
    assert decision.transcript == text


def test_cache_series_and_hints():
    story = CachedStoryItem(id="story1", youtube_id="12345678901", title="Chú Vịt Xám | Cổ Tích", query_hint="vịt con đi lạc | vit xam", channel="", duration_sec=100, size_bytes=1, created_at="", play_count=0, audio_url="/api/audio/story1.mp3")
    for text in ("kể chuyện chú vịt xám đi", "ke chuyen vit con di lac", "chuyện chú vịt sám"):
        decision = parse_intent(text, stories=[story])
        assert decision.action == "play_story"
        assert decision.story_query in ("Chú Vịt Xám", "vịt con đi lạc")


def test_noisy_words_around_a_cached_title():
    story = CachedStoryItem(id="milk", title="Sự Tích Cây Vú Sữa | Kể Bé Nghe", query_hint="Cây Vú Sữa", audio_url="/api/audio/milk.mp3", created_at="")
    for text in ("cái ớt chị sửa tới cây vú sữa", "cách cây vú sữa", "sữa tết cây bú sữa"):
        decision = parse_intent(text, stories=[story])
        assert decision.action == "play_story"
        assert decision.story_query == "Cây Vú Sữa"
    assert parse_intent("con ăn cơm rồi", stories=[story]).action == "retry"


def test_unknown_story_preserves_query_for_safe_resolver():
    text = "Kể chuyện Chú Chuột Tìm Trăng nha"
    decision = parse_intent(text)
    assert decision.action == "play_story"
    assert decision.story_query == text
    assert parse_intent("kể chuyện Tấm Cám", blocked_keywords=["Tấm Cám"]).action == "reject"
    assert parse_intent("kể chuyện Đi Tìm Mặt Trời").action == "play_story"
    assert parse_intent("kể chuyện Chàng Dũng Sĩ").action == "play_story"


@pytest.mark.parametrize("text,minutes", [("hẹn giờ 15 phút", 15), ("hẹn tắt sau hai mươi phút", 20), ("hen ngu nam phut", 5), ("hẹn giờ 999 phút", 180), ("hẹn giờ 0 phút", 1), ("hẹn giờ hai mươi lăm phút", 25), ("hẹn giờ một trăm linh năm phút", 105), ("hẹn giờ một trăm tám mươi phút", 180), ("hẹn giờ mười một phút", 11)])
def test_sleep_minutes(text, minutes):
    decision = parse_intent(text)
    assert decision.action == "sleep_timer"
    assert decision.sleep_minutes == minutes


def test_fairy_tale_wolves_are_allowed():
    assert parse_intent("kể chuyện Sói và bảy chú dê con").safe
