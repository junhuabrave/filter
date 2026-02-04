#include <gtest/gtest.h>
#include "sbe/normalized_message.h"

using namespace mdh;

TEST(NormalizedMessageTest, TradeMessage) {
    NormalizedMessageBuilder builder;
    builder.setSeqNum(12345)
           .setExchangeId(ExchangeId::NYSE)
           .setSendingTime(1000000000)
           .setReceiveTime(1000000100);
    
    auto& trade = builder.buildTrade();
    trade.symbol = SymbolId("AAPL");
    trade.tradeId = 999;
    trade.price = Price(150.25);
    trade.quantity = Quantity(100);
    trade.side = Side::BUY;
    trade.matchTime = 1000000050;
    
    const auto& msg = builder.getMessage();
    
    EXPECT_EQ(msg.header.seqNum, 12345);
    EXPECT_EQ(msg.header.exchangeId, ExchangeId::NYSE);
    EXPECT_EQ(msg.getTemplateId(), TemplateId::TRADE);
    EXPECT_EQ(msg.header.blockLength, TradeMessage::BLOCK_LENGTH);
    
    EXPECT_EQ(msg.body.trade.tradeId, 999);
    EXPECT_DOUBLE_EQ(msg.body.trade.price.toDouble(), 150.25);
    EXPECT_EQ(msg.body.trade.quantity.value, 100);
}

TEST(NormalizedMessageTest, Serialization) {
    NormalizedMessageBuilder builder;
    builder.setSeqNum(42)
           .setExchangeId(ExchangeId::NASDAQ);
    
    auto& quote = builder.buildQuote();
    quote.symbol = SymbolId("MSFT");
    quote.bidPrice = Price(100.00);
    quote.askPrice = Price(100.05);
    quote.bidSize = Quantity(500);
    quote.askSize = Quantity(300);
    
    const auto& msg = builder.getMessage();
    
    // Serialize
    char buffer[512];
    size_t serializedLen = msg.serialize(buffer, sizeof(buffer));
    
    EXPECT_GT(serializedLen, 0);
    EXPECT_EQ(serializedLen, msg.totalSize());
    
    // Deserialize
    NormalizedMessage deserialized;
    EXPECT_TRUE(NormalizedMessage::deserialize(buffer, serializedLen, deserialized));
    
    EXPECT_EQ(deserialized.header.seqNum, 42);
    EXPECT_EQ(deserialized.header.exchangeId, ExchangeId::NASDAQ);
    EXPECT_EQ(deserialized.getTemplateId(), TemplateId::QUOTE);
    EXPECT_EQ(deserialized.body.quote.symbol, quote.symbol);
    EXPECT_EQ(deserialized.body.quote.bidPrice, quote.bidPrice);
    EXPECT_EQ(deserialized.body.quote.askPrice, quote.askPrice);
}

TEST(NormalizedMessageTest, SymbolHashing) {
    SymbolId sym1("AAPL");
    SymbolId sym2("AAPL");
    SymbolId sym3("MSFT");
    
    EXPECT_EQ(sym1, sym2);
    EXPECT_FALSE(sym1 == sym3);
    EXPECT_EQ(sym1.hash(), sym2.hash());
    EXPECT_NE(sym1.hash(), sym3.hash());
}

TEST(NormalizedMessageTest, ShardAssignment) {
    // Verify consistent sharding
    SymbolId symbol("TEST");
    uint32_t numShards = 8;
    
    uint32_t shard1 = getShardId(symbol, numShards);
    uint32_t shard2 = getShardId(symbol, numShards);
    
    EXPECT_EQ(shard1, shard2);
    EXPECT_LT(shard1, numShards);
}

TEST(NormalizedMessageTest, PriceConversion) {
    Price p1(123.45678901);  // More than 8 decimals
    Price p2(0.00000001);    // Minimum precision
    Price p3(-50.5);         // Negative
    
    EXPECT_NEAR(p1.toDouble(), 123.45678901, 1e-8);
    EXPECT_NEAR(p2.toDouble(), 0.00000001, 1e-8);
    EXPECT_NEAR(p3.toDouble(), -50.5, 1e-8);
}
