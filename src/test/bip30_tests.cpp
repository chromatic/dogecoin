// Copyright (c) 2026 The Dogecoin Core developers
// Distributed under the MIT software license, see the accompanying
// file COPYING or http://www.opensource.org/licenses/mit-license.php.

// BIP34 does not rule out duplicate transactions: a coinbase mined before
// BIP34 may already begin with the serialization of a later height.

#include "chainparams.h"
#include "consensus/merkle.h"
#include "consensus/validation.h"
#include "miner.h"
#include "pow.h"
#include "script/interpreter.h"
#include "test/test_bitcoin.h"
#include "validation.h"
#include "validationinterface.h"

#include <boost/test/unit_test.hpp>

namespace {

const int PLANTED_HEIGHT = 241;
const int BIP34_HEIGHT = 242;
const int DUPLICATE_HEIGHT = 320;

struct RejectCatcher : public CValidationInterface {
    std::string reason;

    void BlockChecked(const CBlock&, const CValidationState& state) override
    {
        reason = state.GetRejectReason();
    }
};

struct DuplicateCoinbaseSetup : public TestChain240Setup {
    // Regtest has three parameter sets, chosen by height
    Consensus::Params* params[3];
    Consensus::Params saved[3];
    CScript script;
    CMutableTransaction coinbase;
    RejectCatcher catcher;

    DuplicateCoinbaseSetup()
    {
        const int heights[3] = {0, 10, 20};
        for (int i = 0; i < 3; i++) {
            params[i] = const_cast<Consensus::Params*>(&Params().GetConsensus(heights[i]));
            saved[i] = *params[i];
        }
        script = CScript() << ToByteVector(coinbaseKey.GetPubKey()) << OP_CHECKSIG;
        RegisterValidationInterface(&catcher);

        // A coinbase which already commits to a future height
        coinbase.vin.resize(1);
        coinbase.vin[0].prevout.SetNull();
        coinbase.vin[0].scriptSig = CScript() << DUPLICATE_HEIGHT << OP_0;
        coinbase.vout.resize(1);
        coinbase.vout[0].nValue = COIN;
        coinbase.vout[0].scriptPubKey = script;

        BOOST_REQUIRE_EQUAL(chainActive.Height() + 1, PLANTED_HEIGHT);
        BOOST_REQUIRE(MineWithCoinbase(coinbase));

        // Activate BIP34 on this chain, which must not stop BIP30 being checked
        for (int i = 0; i < 3; i++)
            params[i]->BIP34Height = BIP34_HEIGHT;
        CBlock activation = CreateAndProcessBlock({}, script);
        BOOST_REQUIRE_EQUAL(chainActive.Height(), BIP34_HEIGHT);
        params[0]->BIP34Hash = activation.GetHash();
    }

    ~DuplicateCoinbaseSetup()
    {
        UnregisterValidationInterface(&catcher);
        for (int i = 0; i < 3; i++)
            *params[i] = saved[i];
    }

    // Mine a block with exactly this coinbase; return whether it became the tip
    bool MineWithCoinbase(const CMutableTransaction& tx)
    {
        CBlock block = BlockAssembler(Params()).CreateNewBlock(script, true)->block;
        block.vtx.resize(1);
        block.vtx[0] = MakeTransactionRef(tx);
        block.hashMerkleRoot = BlockMerkleRoot(block);
        while (!CheckProofOfWork(block.GetPoWHash(), block.nBits, Params().GetConsensus(0)))
            ++block.nNonce;
        ProcessNewBlock(Params(), std::make_shared<const CBlock>(block), true, NULL);
        return chainActive.Tip()->GetBlockHash() == block.GetHash();
    }

    void MineTo(int height)
    {
        while (chainActive.Height() < height)
            CreateAndProcessBlock({}, script);
        BOOST_REQUIRE_EQUAL(chainActive.Height(), height);
    }

    CMutableTransaction SpendCoinbase()
    {
        CMutableTransaction spend;
        spend.vin.resize(1);
        spend.vin[0].prevout = COutPoint(coinbase.GetHash(), 0);
        spend.vout.resize(1);
        spend.vout[0].nValue = COIN / 2;
        spend.vout[0].scriptPubKey = script;

        std::vector<unsigned char> sig;
        uint256 hash = SignatureHash(script, spend, 0, SIGHASH_ALL, 0, SIGVERSION_BASE);
        BOOST_REQUIRE(coinbaseKey.Sign(hash, sig));
        sig.push_back((unsigned char)SIGHASH_ALL);
        spend.vin[0].scriptSig << sig;
        return spend;
    }

    // Spend the planted coinbase, duplicate it, then replay the spend while
    // the outputs of the first spend are still unspent
    void CheckReplayRejected(bool fCached)
    {
        MineTo(PLANTED_HEIGHT + 59);
        CMutableTransaction spend = SpendCoinbase();
        CreateAndProcessBlock({spend}, script);
        BOOST_REQUIRE_EQUAL(chainActive.Height(), PLANTED_HEIGHT + 60);

        // The coinbase is fully spent, so BIP30 allows it to appear again
        MineTo(DUPLICATE_HEIGHT - 1);
        BOOST_REQUIRE(MineWithCoinbase(coinbase));
        MineTo(DUPLICATE_HEIGHT + 59);

        {
            LOCK(cs_main);
            BOOST_REQUIRE(pcoinsTip->Flush());
            if (fCached)
                BOOST_REQUIRE(pcoinsTip->AccessCoins(spend.GetHash()));
            BOOST_REQUIRE_EQUAL(pcoinsTip->HaveCoinsInCache(spend.GetHash()), fCached);
        }

        catcher.reason.clear();
        CBlock replay = CreateAndProcessBlock({spend}, script);
        BOOST_CHECK_EQUAL(catcher.reason, "bad-txns-BIP30");
        BOOST_CHECK(chainActive.Tip()->GetBlockHash() != replay.GetHash());
    }
};

}

BOOST_FIXTURE_TEST_SUITE(bip30_tests, DuplicateCoinbaseSetup)

BOOST_AUTO_TEST_CASE(duplicate_unspent_coinbase_rejected)
{
    MineTo(DUPLICATE_HEIGHT - 1);
    catcher.reason.clear();
    BOOST_CHECK(!MineWithCoinbase(coinbase));
    BOOST_CHECK_EQUAL(catcher.reason, "bad-txns-BIP30");
}

BOOST_AUTO_TEST_CASE(replayed_spend_rejected_with_coins_cached)
{
    CheckReplayRejected(true);
}

BOOST_AUTO_TEST_CASE(replayed_spend_rejected_with_coins_on_disk)
{
    CheckReplayRejected(false);
}

BOOST_AUTO_TEST_SUITE_END()
