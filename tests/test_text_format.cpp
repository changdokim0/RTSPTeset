#include <gtest/gtest.h>

#include "tester/text_format.h"

using namespace tester;

TEST(TextFormat, DetectsKind) {
  EXPECT_EQ(DetectTextKind("  <a/>  "), TextKind::Xml);
  EXPECT_EQ(DetectTextKind("{\"a\":1}"), TextKind::Json);
  EXPECT_EQ(DetectTextKind("[1,2]"), TextKind::Json);
  EXPECT_EQ(DetectTextKind("hello"), TextKind::Plain);
  EXPECT_EQ(DetectTextKind(""), TextKind::Plain);
  EXPECT_EQ(DetectTextKind("\xEF\xBB\xBF<a/>"), TextKind::Xml);
}

TEST(TextFormat, XmlIndentsWithTabsAndKeepsLeafElementsInline) {
  const std::string in =
      "<?xml version=\"1.0\"?><tt:MetadataStream xmlns:tt=\"x\"><tt:VideoAnalytics><tt:Frame UtcTime=\"2025-10-19T01:25:29Z\">"
      "<tt:Object ObjectId=\"7\"><tt:Class><tt:Type Likelihood=\"0.9\">Human</tt:Type></tt:Class><tt:Empty/></tt:Object>"
      "</tt:Frame></tt:VideoAnalytics></tt:MetadataStream>";
  const std::string expected =
      "<?xml version=\"1.0\"?>\n"
      "<tt:MetadataStream xmlns:tt=\"x\">\n"
      "\t<tt:VideoAnalytics>\n"
      "\t\t<tt:Frame UtcTime=\"2025-10-19T01:25:29Z\">\n"
      "\t\t\t<tt:Object ObjectId=\"7\">\n"
      "\t\t\t\t<tt:Class>\n"
      "\t\t\t\t\t<tt:Type Likelihood=\"0.9\">Human</tt:Type>\n"
      "\t\t\t\t</tt:Class>\n"
      "\t\t\t\t<tt:Empty/>\n"
      "\t\t\t</tt:Object>\n"
      "\t\t</tt:Frame>\n"
      "\t</tt:VideoAnalytics>\n"
      "</tt:MetadataStream>";
  EXPECT_EQ(PrettyXml(in), expected);
}

TEST(TextFormat, XmlHandlesQuotesCommentsCdataAndWhitespace) {
  const std::string in = "<a  attr=\"x>y\">\n  <!-- c > d -->\n  <b><![CDATA[<raw>]]></b>\n  <c></c>\n</a>";
  const std::string expected = "<a  attr=\"x>y\">\n\t<!-- c > d -->\n\t<b><![CDATA[<raw>]]></b>\n\t<c></c>\n</a>";
  EXPECT_EQ(PrettyXml(in), expected);
}

TEST(TextFormat, JsonIndentsWithTabs) {
  const std::string in = R"({"name":"cam {1}","list":[1,2,{"k":"v\"q"}],"empty":{},"arr":[]})";
  const std::string expected =
      "{\n"
      "\t\"name\": \"cam {1}\",\n"
      "\t\"list\": [\n"
      "\t\t1,\n"
      "\t\t2,\n"
      "\t\t{\n"
      "\t\t\t\"k\": \"v\\\"q\"\n"
      "\t\t}\n"
      "\t],\n"
      "\t\"empty\": {},\n"
      "\t\"arr\": []\n"
      "}";
  EXPECT_EQ(PrettyJson(in), expected);
}

TEST(TextFormat, FormattingIsIdempotent) {
  const std::string xml = "<a><b>1</b><c><d/></c></a>";
  const std::string json = R"({"a":[1,{"b":2}]})";
  EXPECT_EQ(PrettyFormat(PrettyFormat(xml)), PrettyFormat(xml));
  EXPECT_EQ(PrettyFormat(PrettyFormat(json)), PrettyFormat(json));
}

TEST(TextFormat, PlainAndMalformedInputDoNotBreak) {
  TextKind k;
  EXPECT_EQ(PrettyFormat("just text", &k), "just text");
  EXPECT_EQ(k, TextKind::Plain);
  EXPECT_NO_THROW(PrettyXml("<a><b></a></c>>"));
  EXPECT_NO_THROW(PrettyXml("<unterminated attr=\"x"));
  EXPECT_NO_THROW(PrettyJson("{\"a\":[1,2}}}"));
  EXPECT_NO_THROW(PrettyJson("\"open string"));
}
