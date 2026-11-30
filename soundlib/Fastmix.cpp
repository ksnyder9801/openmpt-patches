/*
 * Fastmix.cpp
 * -----------
 * Purpose: Mixer core for rendering samples, mixing plugins, etc...
 * Notes  : If this is Fastmix.cpp, where is Slowmix.cpp? :)
 * Authors: Olivier Lapicque
 *          OpenMPT Devs
 * The OpenMPT source code is released under the BSD license. Read LICENSE for more details.
 */


// FIXME:
// - Playing samples backwards should reverse interpolation LUTs for interpolation modes
//   with more than two taps since they're not symmetric. We might need separate LUTs
//   because otherwise we will add tons of branches.
// - Loop wraparound works pretty well in general, but not at the start of bidi samples.
// - The loop lookahead stuff might still fail for samples with backward loops.

#include "stdafx.h"
#include "Sndfile.h"
#include "AudioCriticalSection.h"
#include "MixerLoops.h"
#include "MixFuncTable.h"
#include "plugins/PlugInterface.h"
#include <cfloat>  // For FLT_EPSILON
#include <algorithm>


OPENMPT_NAMESPACE_BEGIN


/////////////////////////////////////////////////////////////////////////

struct MixLoopState
{
	const int8 * samplePointer = nullptr;
	const int8 * lookaheadPointer = nullptr;
	SmpLength lookaheadStart = 0;
	uint32 maxSamples = 0;
	const uint8 ITPingPongDiff;
	const bool precisePingPongLoops;

	MixLoopState(const CSoundFile &sndFile, const ModChannel &chn)
		: ITPingPongDiff{sndFile.m_playBehaviour[kITPingPongMode] ? uint8(1) : uint8(0)}
		, precisePingPongLoops{!sndFile.m_playBehaviour[kImprecisePingPongLoops]}
	{
		if(chn.pCurrentSample == nullptr)
			return;

		UpdateLookaheadPointers(chn);

		// For platforms that have no fast 64-bit division, precompute this constant
		// as it won't change during the invocation of CreateStereoMix.
		SamplePosition increment = chn.increment;
		if(increment.IsNegative())
			increment.Negate();
		maxSamples = 16384u / (increment.GetUInt() + 1u);
		if(maxSamples < 2)
			maxSamples = 2;
	}

	// Calculate offset of loop wrap-around buffer for this sample.
	void UpdateLookaheadPointers(const ModChannel &chn)
	{
		samplePointer = static_cast<const int8 *>(chn.pCurrentSample);
		lookaheadPointer = nullptr;
		if(!samplePointer)
			return;
		if(chn.nLoopEnd < InterpolationLookaheadBufferSize)
			lookaheadStart = chn.nLoopStart;
		else
			lookaheadStart = std::max(chn.nLoopStart, chn.nLoopEnd - InterpolationLookaheadBufferSize);
		// We only need to apply the loop wrap-around logic if the sample is actually looping.
		// As we round rather than truncate with No Interpolation, we also need the wrap-around logic for samples that are not interpolated.
		if(chn.dwFlags[CHN_LOOP])
		{
			const bool inSustainLoop = chn.InSustainLoop() && chn.nLoopStart == chn.pModSample->nSustainStart && chn.nLoopEnd == chn.pModSample->nSustainEnd;

			// Do not enable wraparound magic if we're previewing a custom loop!
			if(inSustainLoop || (chn.nLoopStart == chn.pModSample->nLoopStart && chn.nLoopEnd == chn.pModSample->nLoopEnd))
			{
				SmpLength lookaheadOffset = 3 * InterpolationLookaheadBufferSize + chn.pModSample->nLength - chn.nLoopEnd;
				if(inSustainLoop)
				{
					lookaheadOffset += 4 * InterpolationLookaheadBufferSize;
				}
				lookaheadPointer = samplePointer + lookaheadOffset * chn.pModSample->GetBytesPerSample();
			}
		}
	}

	// Returns the buffer length required to render a certain amount of samples, based on the channel's playback speed.
	MPT_ATTR_ALWAYSINLINE MPT_INLINE_FORCE static uint32 DistanceToBufferLength(SamplePosition from, SamplePosition to, SamplePosition inc)
	{
		if(from < to)
			return static_cast<uint32>((to - from - SamplePosition(1)) / inc) + 1;
		else
			return 1;
	}

	// Check how many samples can be rendered without encountering loop or sample end, and also update loop position / direction
	MPT_ATTR_ALWAYSINLINE MPT_INLINE_FORCE uint32 GetSampleCount(ModChannel &chn, uint32 nSamples) const
	{
		const int32 nLoopStart = chn.dwFlags[CHN_LOOP] ? chn.nLoopStart : 0;
		SamplePosition nInc = chn.increment;

		if(nSamples <= 0 || nInc.IsZero() || !chn.nLength || !samplePointer)
			return 0;

		// Part 1: Making sure the play position is valid, and if necessary, invert the play direction in case we reached a loop boundary of a ping-pong loop.
		chn.pCurrentSample = samplePointer;

		// Under zero ?
		if (chn.position.GetInt() < nLoopStart)
		{
			if (nInc.IsNegative())
			{
				// Invert loop direction for bidi loops
				chn.position = SamplePosition(nLoopStart + nLoopStart, 0) - chn.position;
				if ((chn.position.GetInt() < nLoopStart) || (chn.position.GetUInt() >= (nLoopStart + chn.nLength) / 2))
				{
					chn.position.Set(nLoopStart, 0);
				}
				if(chn.dwFlags[CHN_PINGPONGLOOP])
				{
					chn.dwFlags.reset(CHN_PINGPONGFLAG); // go forward
					nInc.Negate();
					chn.increment = nInc;
				} else
				{
					chn.position.SetInt(chn.nLength - 1);
				}
				if(!chn.dwFlags[CHN_LOOP] || chn.position.GetUInt() >= chn.nLength)
				{
					chn.position.Set(chn.nLength);
					return 0;
				}
			} else
			{
				// We probably didn't hit the loop end yet (first loop), so we do nothing
				if (chn.position.GetInt() < 0) chn.position.SetInt(0);
			}
		} else if (chn.position.GetUInt() >= chn.nLength)
		{
			// Past the end
			if(!chn.dwFlags[CHN_LOOP])
				return 0; // not looping -> stop this channel
			if(chn.dwFlags[CHN_PINGPONGLOOP])
			{
				// Invert loop
				if (nInc.IsPositive())
				{
					nInc.Negate();
					chn.increment = nInc;
				}
				chn.dwFlags.set(CHN_PINGPONGFLAG);

				// Adjust loop position
				if(precisePingPongLoops)
				{
					// More accurate loop end overshoot calculation.
					// Test cases: BidiPrecision.it, BidiPrecision.xm
					const auto overshoot = chn.position - SamplePosition(chn.nLength, 0);
					const auto loopLength = chn.nLoopEnd - chn.nLoopStart - ITPingPongDiff;
					if(overshoot.GetUInt() < loopLength)
						chn.position = SamplePosition(chn.nLength - ITPingPongDiff, 0) - overshoot;
					else
						chn.position = SamplePosition(chn.nLoopStart, 0);
				} else
				{
					SamplePosition invFract = chn.position.GetInvertedFract();
					chn.position = SamplePosition(chn.nLength - (chn.position.GetInt() - chn.nLength) - invFract.GetInt(), invFract.GetFract());
					if(chn.position.GetUInt() <= chn.nLoopStart || chn.position.GetUInt() >= chn.nLength)
					{
						// Impulse Tracker's software mixer would put a -2 (instead of -1) in the following line (doesn't happen on a GUS)
						chn.position.SetInt(chn.nLength - std::min(chn.nLength, static_cast<SmpLength>(ITPingPongDiff + 1)));
					}
				}
			} else
			{
				if (nInc.IsNegative()) // This is a bug
				{
					nInc.Negate();
					chn.increment = nInc;
				}
				// Restart at loop start
				chn.position += SamplePosition(nLoopStart - chn.nLength, 0);
				MPT_ASSERT(chn.position.GetInt() >= nLoopStart);
				// Interpolate correctly after wrapping around
				chn.dwFlags.set(CHN_WRAPPED_LOOP);
			}
		}

		// Part 2: Compute how many samples we can render until we reach the end of sample / loop boundary / etc.

		SamplePosition nPos = chn.position;
		const SmpLength nPosInt = nPos.GetUInt();
		if(nPos.GetInt() < nLoopStart)
		{
			// too big increment, and/or too small loop length
			if(nPos.IsNegative() || nInc.IsNegative())
				return 0;
		} else
		{
			// Not testing for equality since we might be going backwards from the very end of the sample
			if(nPosInt > chn.nLength)
				return 0;
			// If going forwards and we're preceisely at the end, there's no point in going further
			if(nPosInt == chn.nLength && nInc.IsPositive())
				return 0;
		}
		uint32 nSmpCount = nSamples;
		SamplePosition nInv = nInc;
		if (nInc.IsNegative())
		{
			nInv.Negate();
		}
		LimitMax(nSamples, maxSamples);
		SamplePosition incSamples = nInc * (nSamples - 1);
		int32 nPosDest = (nPos + incSamples).GetInt();

		const bool isAtLoopStart = (nPosInt >= chn.nLoopStart && nPosInt < chn.nLoopStart + InterpolationLookaheadBufferSize);
		if(!isAtLoopStart)
		{
			chn.dwFlags.reset(CHN_WRAPPED_LOOP);
		}

		// Loop wrap-around magic.
		bool checkDest = true;
		if(lookaheadPointer != nullptr)
		{
			if(nPosInt >= lookaheadStart)
			{
				// We are close to the loop end
				if(nInc.IsNegative())
				{
					// Going backward -> only go up to start of lookahead area
					nSmpCount = DistanceToBufferLength(SamplePosition(lookaheadStart, 0), nPos, nInv);
					chn.pCurrentSample = lookaheadPointer;
				} else if(nPosInt <= chn.nLoopEnd)
				{
					// Going forward, approaching loop end -> only go up to end of loop
					nSmpCount = DistanceToBufferLength(nPos, SamplePosition(chn.nLoopEnd, 0), nInv);
					chn.pCurrentSample = lookaheadPointer;
				} else
				{
					// We are already past the end of the loop
					nSmpCount = DistanceToBufferLength(nPos, SamplePosition(chn.nLength, 0), nInv);
				}
				checkDest = false;
			} else if(chn.dwFlags[CHN_WRAPPED_LOOP] && isAtLoopStart)
			{
				// We just restarted the loop, so interpolate correctly after wrapping around
				nSmpCount = DistanceToBufferLength(nPos, SamplePosition(nLoopStart + InterpolationLookaheadBufferSize, 0), nInv);
				chn.pCurrentSample = lookaheadPointer + (chn.nLoopEnd - nLoopStart) * chn.pModSample->GetBytesPerSample();
				checkDest = false;
			} else if(nInc.IsPositive() && static_cast<SmpLength>(nPosDest) >= lookaheadStart && nSmpCount > 1)
			{
				// We shouldn't read that far if we're not using the pre-computed wrap-around buffer.
				nSmpCount = DistanceToBufferLength(nPos, SamplePosition(lookaheadStart, 0), nInv);
				checkDest = false;
			}
		}

		if(checkDest)
		{
			// Fix up sample count if target position is invalid
			if (nInc.IsNegative())
			{
				if (nPosDest < nLoopStart)
				{
					nSmpCount = DistanceToBufferLength(SamplePosition(nLoopStart, 0), nPos, nInv);
				}
			} else
			{
				if (nPosDest >= (int32)chn.nLength)
				{
					nSmpCount = DistanceToBufferLength(nPos, SamplePosition(chn.nLength, 0), nInv);
				}
			}
		}

		Limit(nSmpCount, uint32(1u), nSamples);

#ifdef MPT_BUILD_DEBUG
		{
			SmpLength posDest = (nPos + nInc * (nSmpCount - 1)).GetUInt();
			MPT_MAYBE_CONSTANT_IF(posDest < 0 || posDest > chn.nLength)
			{
				// We computed an invalid delta!
				MPT_ASSERT_NOTREACHED();
				return 0;
			}
		}
#endif

		return nSmpCount;
	}
};


// Render count * number of channels samples
void CSoundFile::CreateStereoMix(int count)
{
	if(!count)
		return;

	// Resetting sound buffer
	StereoFill(MixSoundBuffer, count, m_dryROfsVol, m_dryLOfsVol);
	if(m_MixerSettings.gnChannels > 2)
		StereoFill(MixRearBuffer, count, m_surroundROfsVol, m_surroundLOfsVol);

	// Channels that are actually mixed and not skipped (because they are paused or muted)
	CHANNELINDEX numChannelsMixed = 0;

	for(uint32 nChn = 0; nChn < m_nMixChannels; nChn++)
	{
		if(MixChannel(count, m_PlayState.Chn[m_PlayState.ChnMix[nChn]], m_PlayState.ChnMix[nChn], numChannelsMixed < m_MixerSettings.m_nMaxMixChannels))
			numChannelsMixed++;
	}
	m_nMixStat = std::max(m_nMixStat, numChannelsMixed);
}


std::pair<mixsample_t *, mixsample_t *> CSoundFile::GetChannelOffsets(const ModChannel &chn, CHANNELINDEX channel)
{
	mixsample_t *pOfsR = &m_dryROfsVol;
	mixsample_t *pOfsL = &m_dryLOfsVol;
#ifndef NO_REVERB
	if(((m_MixerSettings.DSPMask & SNDDSP_REVERB) && !chn.dwFlags[CHN_NOREVERB]) || chn.dwFlags[CHN_REVERB])
	{
		pOfsR = &m_RvbROfsVol;
		pOfsL = &m_RvbLOfsVol;
	}
#endif
	if(chn.dwFlags[CHN_SURROUND] && m_MixerSettings.gnChannels > 2)
	{
		pOfsR = &m_surroundROfsVol;
		pOfsL = &m_surroundLOfsVol;
	}
	// Look for plugins associated with this implicit tracker channel.
	const PLUGINDEX mixPlugin = GetBestPlugin(chn, channel, PrioritiseInstrument, RespectMutes);
	if((mixPlugin > 0) && (mixPlugin <= MAX_MIXPLUGINS) && m_MixPlugins[mixPlugin - 1].pMixPlugin != nullptr)
	{
		// Render into plugin buffer instead of global buffer
		SNDMIXPLUGINSTATE &mixState = m_MixPlugins[mixPlugin - 1].pMixPlugin->m_MixState;
		if(mixState.pMixBuffer)
		{
			pOfsR = &mixState.nVolDecayR;
			pOfsL = &mixState.nVolDecayL;
		}
	}
	return std::make_pair(pOfsL, pOfsR);
}


bool CSoundFile::MixChannel(int count, ModChannel &chn, CHANNELINDEX channel, bool doMix)
{
	if(chn.pCurrentSample || chn.nLOfs || chn.nROfs)
	{
		auto [pOfsL, pOfsR] = GetChannelOffsets(chn, channel);

		uint32 functionNdx = MixFuncTable::ResamplingModeToMixFlags(static_cast<ResamplingMode>(chn.resamplingMode));
		if(chn.dwFlags[CHN_16BIT]) functionNdx |= MixFuncTable::ndx16Bit;
		if(chn.dwFlags[CHN_STEREO]) functionNdx |= MixFuncTable::ndxStereo;
#ifndef NO_FILTER
		if(chn.dwFlags[CHN_FILTER]) functionNdx |= MixFuncTable::ndxFilter;
#endif

		mixsample_t *pbuffer = MixSoundBuffer;
#ifndef NO_REVERB
		if(((m_MixerSettings.DSPMask & SNDDSP_REVERB) && !chn.dwFlags[CHN_NOREVERB]) || chn.dwFlags[CHN_REVERB])
		{
			m_Reverb.TouchReverbSendBuffer(ReverbSendBuffer, m_RvbROfsVol, m_RvbLOfsVol, count);
			pbuffer = ReverbSendBuffer;
		}
#endif
		if(chn.dwFlags[CHN_SURROUND] && m_MixerSettings.gnChannels > 2)
		{
			pbuffer = MixRearBuffer;
		}

		// Look for plugins associated with this implicit tracker channel.
		const PLUGINDEX mixPlugin = GetBestPlugin(chn, channel, PrioritiseInstrument, RespectMutes);
		if((mixPlugin > 0) && (mixPlugin <= MAX_MIXPLUGINS) && m_MixPlugins[mixPlugin - 1].pMixPlugin != nullptr)
		{
			// Render into plugin buffer instead of global buffer
			SNDMIXPLUGINSTATE &mixState = m_MixPlugins[mixPlugin - 1].pMixPlugin->m_MixState;
			if (mixState.pMixBuffer)
			{
				pbuffer = mixState.pMixBuffer;
				if (!(mixState.dwFlags & SNDMIXPLUGINSTATE::psfMixReady))
				{
					StereoFill(pbuffer, count, *pOfsR, *pOfsL);
					mixState.dwFlags |= SNDMIXPLUGINSTATE::psfMixReady;
				}
			}
		}

		if(chn.isPaused)
		{
			EndChannelOfs(chn, pbuffer, count);
			*pOfsR += chn.nROfs;
			*pOfsL += chn.nLOfs;
			chn.nROfs = chn.nLOfs = 0;
			return false;
		}

		MixLoopState mixLoopState(*this, chn);

		////////////////////////////////////////////////////
		bool addToMix = false;
		int nsamples = count;
		// Keep mixing this sample until the buffer is filled.
		do
		{
			uint32 nrampsamples = nsamples;
			int32 nSmpCount;
			if(chn.nRampLength > 0)
			{
				if (nrampsamples > chn.nRampLength) nrampsamples = chn.nRampLength;
			}

			if((nSmpCount = mixLoopState.GetSampleCount(chn, nrampsamples)) <= 0)
			{
				// Stopping the channel
				chn.pCurrentSample = nullptr;
				chn.nLength = 0;
				chn.position.Set(0);
				chn.nRampLength = 0;
				EndChannelOfs(chn, pbuffer, nsamples);
				*pOfsR += chn.nROfs;
				*pOfsL += chn.nLOfs;
				chn.nROfs = chn.nLOfs = 0;
				chn.dwFlags.reset(CHN_PINGPONGFLAG);
				break;
			}

			// Should we mix this channel?
			if(!doMix                                                   // Too many channels
			   || (!chn.nRampLength && !(chn.leftVol | chn.rightVol)))  // Channel is completely silent
			{
				chn.position += chn.increment * nSmpCount;
				chn.nROfs = chn.nLOfs = 0;
				pbuffer += nSmpCount * 2;
				addToMix = false;
			}
#ifdef MODPLUG_TRACKER
			else if(m_SamplePlayLengths != nullptr)
			{
				// Detecting the longest play time for each sample for optimization
				SmpLength pos = chn.position.GetUInt();
				chn.position += chn.increment * nSmpCount;
				if(!chn.increment.IsNegative())
				{
					pos = chn.position.GetUInt();
				}
				size_t smp = std::distance(static_cast<const ModSample*>(static_cast<std::decay<decltype(Samples)>::type>(Samples)), chn.pModSample);
				if(smp < m_SamplePlayLengths->size())
				{
					(*m_SamplePlayLengths)[smp] = std::max((*m_SamplePlayLengths)[smp], pos);
				}
			}
#endif
			else
			{
				// Do mixing
				mixsample_t *pbufmax = pbuffer + (nSmpCount * 2);
				chn.nROfs = -*(pbufmax - 2);
				chn.nLOfs = -*(pbufmax - 1);

#ifdef MPT_BUILD_DEBUG
				SamplePosition targetpos = chn.position + chn.increment * nSmpCount;
#endif
				MixFuncTable::Functions[functionNdx | (chn.nRampLength ? MixFuncTable::ndxRamp : 0)](chn, m_Resampler, pbuffer, nSmpCount);
#ifdef MPT_BUILD_DEBUG
				MPT_ASSERT(chn.position.GetUInt() == targetpos.GetUInt());
#endif

				chn.nROfs += *(pbufmax - 2);
				chn.nLOfs += *(pbufmax - 1);
				pbuffer = pbufmax;
				addToMix = true;
			}

			nsamples -= nSmpCount;
			if (chn.nRampLength)
			{
				if (chn.nRampLength <= static_cast<uint32>(nSmpCount))
				{
					// Ramping is done
					chn.nRampLength = 0;
					chn.leftVol = chn.newLeftVol;
					chn.rightVol = chn.newRightVol;
					chn.rightRamp = chn.leftRamp = 0;
					if(chn.dwFlags[CHN_NOTEFADE] && !chn.nFadeOutVol)
					{
						chn.nLength = 0;
						chn.pCurrentSample = nullptr;
					}
				} else
				{
					chn.nRampLength -= nSmpCount;
				}
			}

			const bool pastLoopEnd = chn.position.GetUInt() >= chn.nLoopEnd && chn.dwFlags[CHN_LOOP];
			const bool pastSampleEnd = chn.position.GetUInt() >= chn.nLength && !chn.dwFlags[CHN_LOOP] && chn.nLength && !chn.nMasterChn;
			const bool doSampleSwap = m_playBehaviour[kMODSampleSwap] && chn.swapSampleIndex && chn.swapSampleIndex <= GetNumSamples() && chn.pModSample != &Samples[chn.swapSampleIndex];
			if((pastLoopEnd || pastSampleEnd) && doSampleSwap)
			{
				// ProTracker compatibility: Instrument changes without a note do not happen instantly, but rather when the sample loop has finished playing.
				// Test case: PTInstrSwap.mod, PTSwapNoLoop.mod
#ifdef MODPLUG_TRACKER
				if(m_SamplePlayLengths != nullptr)
				{
					// Even if the sample was playing at zero volume, we need to retain its full length for correct sample swap timing
					size_t smp = std::distance(static_cast<const ModSample *>(static_cast<std::decay<decltype(Samples)>::type>(Samples)), chn.pModSample);
					if(smp < m_SamplePlayLengths->size())
					{
						(*m_SamplePlayLengths)[smp] = std::max((*m_SamplePlayLengths)[smp], std::min(chn.nLength, chn.position.GetUInt()));
					}
				}
#endif
				const ModSample &smp = Samples[chn.swapSampleIndex];
				chn.pModSample = &smp;
				chn.pCurrentSample = smp.samplev();
				chn.dwFlags = (chn.dwFlags & CHN_CHANNELFLAGS) | smp.uFlags;
				if(smp.uFlags[CHN_LOOP])
					chn.nLength = smp.nLoopEnd;
				else if(!m_playBehaviour[kMODOneShotLoops])
					chn.nLength = smp.nLength;
				else
					chn.nLength = 0; // non-looping sample continue in oneshot mode (i.e. they will most probably just play silence)
				chn.nLoopStart = smp.nLoopStart;
				chn.nLoopEnd = smp.nLoopEnd;
				chn.position.SetInt(chn.nLoopStart);
				chn.swapSampleIndex = 0;
				mixLoopState.UpdateLookaheadPointers(chn);
				if(!chn.pCurrentSample)
					break;
			} else if(pastLoopEnd && !doSampleSwap && m_playBehaviour[kMODOneShotLoops] && chn.nLoopStart == 0)
			{
				// ProTracker "oneshot" loops (if loop start is 0, play the whole sample once and then repeat until loop end)
				chn.position.SetInt(0);
				chn.nLoopEnd = chn.nLength = chn.pModSample->nLoopEnd;
			}
		} while(nsamples > 0);

		// Restore sample pointer in case it got changed through loop wrap-around
		chn.pCurrentSample = mixLoopState.samplePointer;
	
		if(addToMix && mixPlugin > 0 && mixPlugin <= MAX_MIXPLUGINS && m_MixPlugins[mixPlugin - 1].pMixPlugin)
		{
			m_MixPlugins[mixPlugin - 1].pMixPlugin->ResetSilence();
		}
		return addToMix;
	}
	return false;
}


PluginRoutingPlan<MAX_MIXPLUGINS> CSoundFile::GetPluginRoutingPlan() const
{
	using Plan = PluginRoutingPlan<MAX_MIXPLUGINS>;
	std::array<Plan::Slot, MAX_MIXPLUGINS> slots{};
	for(PLUGINDEX slot = 0; slot < MAX_MIXPLUGINS; slot++)
	{
		const auto &plugin = m_MixPlugins[slot];
		slots[slot].active = plugin.pMixPlugin != nullptr
			&& plugin.pMixPlugin->m_MixState.pMixBuffer != nullptr
			&& plugin.pMixPlugin->m_mixBuffer.Ok();
		slots[slot].masterEffect = plugin.IsMasterEffect();
		slots[slot].output = plugin.GetOutputPlugin();
		slots[slot].readsDestination = !plugin.IsBypassed() && plugin.GetMixMode() == PluginMixMode::MiddleSubtract;
	}
	return Plan::Build(slots);
}


PluginProcessingPlan<MAX_MIXPLUGINS> CSoundFile::GetPluginProcessingPlan() const
{
	using Plan = PluginProcessingPlan<MAX_MIXPLUGINS>;
	const auto routing = GetPluginRoutingPlan();
	std::array<Plan::Samples, MAX_MIXPLUGINS> latencies{};
	std::array<std::size_t, MAX_MIXPLUGINS> controlOutputs{};
	for(PLUGINDEX slot = 0; slot < MAX_MIXPLUGINS; slot++)
	{
		const auto &plugin = m_MixPlugins[slot];
		// The legacy bypass path passes input through without plugin latency.
		// Auto-suspend is a silence optimization and retains nominal latency.
		if(routing.nodes[slot].active && !plugin.IsBypassed())
			latencies[slot] = plugin.GetEffectiveLatency(plugin.pMixPlugin->GetLatency());
		controlOutputs[slot] = plugin.GetOutputPlugin();
	}
	return Plan::Build(routing, latencies, controlOutputs);
}


void CSoundFile::ResetPluginRenderState()
{
	// The audio thread holds this recursive lock until every worker finishes.
	// Non-audio callers must never release graph-owned buffers during a batch.
	CriticalSection cs;
	if(m_pluginRenderer)
	{
		ResetOutputPosition();
		for(auto &plugin : m_MixPlugins)
		{
			if(plugin.pMixPlugin)
			{
				plugin.pMixPlugin->SetRenderEventTiming(false);
				plugin.pMixPlugin->ResetRenderEventTiming();
			}
		}
	}
	m_pluginRenderer.reset();
	m_pluginRenderConfigurationRejected = false;
}


PluginDiagnostics<MAX_MIXPLUGINS>::Snapshot CSoundFile::GetPluginRenderDiagnostics() const
{
	CriticalSection cs;
	return m_pluginDiagnostics.Get();
}


bool CSoundFile::ProcessPluginsCompensated(uint32 nCount, bool positionChanged)
{
	PluginRenderState::Configuration configuration;
	configuration.sampleRate = m_MixerSettings.gdwMixingFreq;
	bool hasLatency = false;
	const auto workerCount = std::min<uint32>(m_MixerSettings.PluginProcessingWorkers, 16);
	for(PLUGINDEX slot = 0; slot < MAX_MIXPLUGINS; slot++)
	{
		const auto &plugin = m_MixPlugins[slot];
		auto &route = configuration.slots[slot];
		route.active = plugin.pMixPlugin != nullptr
			&& plugin.pMixPlugin->m_MixState.pMixBuffer != nullptr
			&& plugin.pMixPlugin->m_mixBuffer.Ok();
		route.masterEffect = plugin.IsMasterEffect();
		route.output = plugin.GetOutputPlugin();
		route.readsDestination = !plugin.IsBypassed() && plugin.GetMixMode() == PluginMixMode::MiddleSubtract;
		configuration.identities[slot] = plugin.pMixPlugin;
		if(route.active && !plugin.IsBypassed())
		{
			configuration.latencies[slot] = m_MixerSettings.PluginLatencyCompensation ? plugin.GetEffectiveLatency(plugin.pMixPlugin->GetLatency()) : 0;
			hasLatency |= configuration.latencies[slot] != 0;
		}
	}
	// Preserve the original accumulation order and silence handling exactly
	// when no compensation is required.
	if(!hasLatency && workerCount < 2)
	{
		ResetPluginRenderState();
		return false;
	}
	if(m_pluginRenderConfigurationRejected && m_rejectedPluginRenderConfiguration == configuration)
		return false;
	if(!m_pluginRenderer || !m_pluginRenderer->Matches(configuration))
	{
		ResetPluginRenderState();
		ResetOutputPosition();
		// Routing and reported latency can change while playing. Reconfigure
		// only at a block boundary; steady-state rendering never allocates.
		// If preparation fails, use the legacy renderer for this configuration.
		auto reject = [&]()
		{
			m_pluginRenderer.reset();
			m_rejectedPluginRenderConfiguration = configuration;
			m_pluginRenderConfigurationRejected = true;
		};
		try
		{
			m_pluginRenderer = std::make_unique<PluginRenderState>(configuration);
			m_pluginRenderConfigurationRejected = false;
		} catch(mpt::out_of_memory error)
		{
			mpt::delete_out_of_memory(error);
			reject();
			return false;
#if MPT_DETECTED_MFC
		} catch(const std::bad_alloc &)
		{
			reject();
			return false;
#endif
		} catch(const std::length_error &)
		{
			reject();
			return false;
		}
	}
	if(positionChanged)
	{
		m_pluginRenderer->Reset();
		ResetOutputPosition();
		for(auto &plugin : m_MixPlugins)
		{
			if(plugin.pMixPlugin)
				plugin.pMixPlugin->ResetRenderEventTiming();
		}
	}
	m_pluginRenderer->Capture(PluginRenderState::Routing::MasterSamples, MixFloatBuffer[0], MixFloatBuffer[1], nCount);
	for(PLUGINDEX slot = 0; slot < MAX_MIXPLUGINS; slot++)
	{
		if(!configuration.slots[slot].active)
			continue;
		const auto &buffer = m_MixPlugins[slot].pMixPlugin->m_mixBuffer;
		m_MixPlugins[slot].pMixPlugin->SetRenderEventTiming(m_MixerSettings.PluginLatencyCompensation, m_pluginRenderer->GetProcessing().nodes[slot].inputLatency);
		m_pluginRenderer->Capture(MAX_MIXPLUGINS + slot, buffer.GetInputBuffer(0), buffer.GetInputBuffer(1), nCount);
	}
	// Position notifications may call shared host services. Complete them before
	// starting any worker, even for plugins which opt into worker processing.
	if(positionChanged)
		for(std::size_t slot = 0; slot < MAX_MIXPLUGINS; slot++)
			if(configuration.slots[slot].active)
				m_MixPlugins[slot].pMixPlugin->PositionChanged();
#ifdef MODPLUG_TRACKER
	if(workerCount >= 2 && (!m_pluginWorkers || m_pluginWorkers->Size() != workerCount))
	{
		try { m_pluginWorkers = std::make_unique<PluginWorkers>(workerCount); }
		catch(const std::exception &) { m_pluginWorkers.reset(); }
	}
	if(workerCount < 2) m_pluginWorkers.reset();
#endif
	bool onWorker = false;
	auto render = [&](std::size_t slot)
	{
		auto &plugin = m_MixPlugins[slot];
		IMixPlugin *object = plugin.pMixPlugin;
		float *inputL = object->m_mixBuffer.GetInputBuffer(0);
		float *inputR = object->m_mixBuffer.GetInputBuffer(1);
		m_pluginRenderer->RenderNode(slot, inputL, inputR, nCount,
			[&](float *outputL, float *outputR, PluginStereoDelay &dryDelay)
			{
				if(plugin.IsBypassed())
				{
					for(uint32 frame = 0; frame < nCount; frame++)
					{
						outputL[frame] += inputL[frame];
						outputR[frame] += inputR[frame];
					}
				} else
				{
					// Delayed input and output may still contain tails. Do not
					// auto-suspend based on the current undelayed sample block.
					object->ResetSilence();
					if(onWorker)
						object->ProcessOnWorker(outputL, outputR, nCount, dryDelay);
					else
						object->ProcessWithDryDelay(outputL, outputR, nCount, dryDelay);
				}
			});
		object->m_MixState.dwFlags &= ~SNDMIXPLUGINSTATE::psfHasInput;
	};
	// A main-thread plugin can call host services which touch other slots.
	// Preserve the complete slot order until every active plugin in this graph
	// provides the worker contract; a per-batch fallback alone is insufficient.
	bool workerGraph = workerCount >= 2;
	auto &diagnostics = m_pluginDiagnostics.current;
#ifdef MODPLUG_TRACKER
	diagnostics.available = m_pluginWorkers ? m_pluginWorkers->Size() : 0;
#endif
	std::array<std::size_t, MAX_MIXPLUGINS + 1> batchWidths{};
	for(const auto &node : m_pluginRenderer->GetProcessing().nodes)
		if(node.batch) diagnostics.widestBatch = std::max(diagnostics.widestBatch, ++batchWidths[node.batch]);
	diagnostics.fallback = workerGraph ? nullptr : "Workers disabled";
	for(std::size_t slot = 0; slot < MAX_MIXPLUGINS; slot++)
		if(configuration.slots[slot].active && !m_MixPlugins[slot].IsBypassed())
		{
			const auto reason = m_MixPlugins[slot].pMixPlugin->WorkerFallbackReason();
			if(reason && workerGraph)
			{
				diagnostics.fallback = reason;
				diagnostics.fallbackSlot = slot;
			}
			workerGraph &= reason == nullptr;
		}
	if(!workerGraph)
	{
		const auto start = PluginClockNanoseconds();
		for(std::size_t slot = 0; slot < MAX_MIXPLUGINS; slot++)
			if(configuration.slots[slot].active) render(slot);
		diagnostics.one += PluginClockNanoseconds() - start;
		m_pluginRenderer->Finish(MixFloatBuffer[0], MixFloatBuffer[1], nCount);
		return true;
	}
#ifdef MODPLUG_TRACKER
	diagnostics.available = m_pluginWorkers ? m_pluginWorkers->Size() : 0;
	if(!m_pluginWorkers) diagnostics.fallback = "Worker pool unavailable";
#endif
	std::uint64_t usedWorkers = 0;
	const auto &processing = m_pluginRenderer->GetProcessing();
	if(processing.serialControlRouting) diagnostics.fallback = "Backward or self MIDI/control routing";
	for(std::size_t batch = 1; batch <= processing.batchCount; batch++)
	{
		std::array<std::size_t, MAX_MIXPLUGINS> slots{};
		const auto batchStart = PluginClockNanoseconds();
		std::size_t count = 0;
		bool eligible = true;
		for(std::size_t slot = 0; slot < MAX_MIXPLUGINS; slot++)
		{
			if(processing.nodes[slot].batch != batch) continue;
			slots[count++] = slot;
			eligible &= m_MixPlugins[slot].IsBypassed() || m_MixPlugins[slot].pMixPlugin->CanProcessOnWorker();
		}
		diagnostics.widestBatch = std::max(diagnostics.widestBatch, count);
		auto recordBatch = [&]() {
			const auto elapsed = PluginClockNanoseconds() - batchStart;
			if(elapsed > diagnostics.slowestBatch)
			{
				diagnostics.slowestBatch = elapsed;
				diagnostics.slowestSlots.reset();
				for(std::size_t i = 0; i < count; i++) diagnostics.slowestSlots.set(slots[i]);
			}
		};
#ifdef MODPLUG_TRACKER
		if(eligible && count > 1 && m_pluginWorkers)
		{
			onWorker = true;
			std::exception_ptr error;
			try { m_pluginWorkers->Run(slots.data(), count, render); }
			catch(...) { error = std::current_exception(); }
			onWorker = false;
			const auto &statistics = m_pluginWorkers->GetStatistics();
			diagnostics.one += statistics.one; diagnostics.many += statistics.many;
			diagnostics.waiting += statistics.waiting;
			diagnostics.concurrency = std::max(diagnostics.concurrency, statistics.peak);
			usedWorkers |= statistics.used;
			for(std::size_t index = 0; index < count; index++)
				m_MixPlugins[slots[index]].pMixPlugin->FinishWorkerProcessing();
			recordBatch();
			if(error) std::rethrow_exception(error);
			continue;
		}
#else
		MPT_UNREFERENCED_PARAMETER(eligible);
#endif
		const auto serialStart = PluginClockNanoseconds();
		for(std::size_t index = 0; index < count; index++) render(slots[index]);
		diagnostics.one += PluginClockNanoseconds() - serialStart;
		recordBatch();
	}
	for(; usedWorkers; usedWorkers >>= 1) diagnostics.used += usedWorkers & 1;
	m_pluginRenderer->Finish(MixFloatBuffer[0], MixFloatBuffer[1], nCount);
	return true;
}


void CSoundFile::ProcessPlugins(uint32 nCount)
{
	m_pluginDiagnostics.current = {};
	m_pluginDiagnostics.current.requested = m_MixerSettings.PluginProcessingWorkers;
	m_pluginDiagnostics.current.budget = static_cast<std::uint64_t>(nCount) * 1000000000 / m_MixerSettings.gdwMixingFreq;
	struct Measurement
	{
		PluginDiagnostics<MAX_MIXPLUGINS> &diagnostics;
		std::uint64_t start = PluginClockNanoseconds();
		~Measurement() { diagnostics.current.render = PluginClockNanoseconds() - start; diagnostics.Commit(); }
	} measurement{m_pluginDiagnostics};
	// If any sample channels are active or any plugin has some input, possibly suspended master plugins need to be woken up.
	bool masterHasInput = (m_nMixStat > 0);

#ifdef MPT_INTMIXER
	const float IntToFloat = m_PlayConfig.getIntToFloat();
	const float FloatToInt = m_PlayConfig.getFloatToInt();
#endif // MPT_INTMIXER

	// Setup float inputs from samples
	for(PLUGINDEX plug = 0; plug < MAX_MIXPLUGINS; plug++)
	{
		SNDMIXPLUGIN &plugin = m_MixPlugins[plug];
		if(plugin.pMixPlugin != nullptr
			&& plugin.pMixPlugin->m_MixState.pMixBuffer != nullptr
			&& plugin.pMixPlugin->m_mixBuffer.Ok())
		{
			IMixPlugin *mixPlug = plugin.pMixPlugin;
			SNDMIXPLUGINSTATE &state = mixPlug->m_MixState;

			//We should only ever reach this point if the song is playing.
			if (!mixPlug->IsSongPlaying())
			{
				//Plugin doesn't know it is in a song that is playing;
				//we must have added it during playback. Initialise it!
				mixPlug->NotifySongPlaying(true);
				mixPlug->Resume();
			}


			// Setup float input
			float *plugInputL = mixPlug->m_mixBuffer.GetInputBuffer(0);
			float *plugInputR = mixPlug->m_mixBuffer.GetInputBuffer(1);
			if (state.dwFlags & SNDMIXPLUGINSTATE::psfMixReady)
			{
#ifdef MPT_INTMIXER
				StereoMixToFloat(state.pMixBuffer, plugInputL, plugInputR, nCount, IntToFloat);
#else
				DeinterleaveStereo(state.pMixBuffer, plugInputL, plugInputR, nCount);
#endif // MPT_INTMIXER
			} else if (state.nVolDecayR || state.nVolDecayL)
			{
				StereoFill(state.pMixBuffer, nCount, state.nVolDecayR, state.nVolDecayL);
#ifdef MPT_INTMIXER
				StereoMixToFloat(state.pMixBuffer, plugInputL, plugInputR, nCount, IntToFloat);
#else
				DeinterleaveStereo(state.pMixBuffer, plugInputL, plugInputR, nCount);
#endif // MPT_INTMIXER
			} else
			{
				memset(plugInputL, 0, nCount * sizeof(plugInputL[0]));
				memset(plugInputR, 0, nCount * sizeof(plugInputR[0]));
			}
			state.dwFlags &= ~SNDMIXPLUGINSTATE::psfMixReady;
			
			if(!plugin.IsMasterEffect() && !(state.dwFlags & SNDMIXPLUGINSTATE::psfSilenceBypass))
			{
				masterHasInput = true;
			}
		}
	}
	// Convert mix buffer
#ifdef MPT_INTMIXER
	StereoMixToFloat(MixSoundBuffer, MixFloatBuffer[0], MixFloatBuffer[1], nCount, IntToFloat);
#else
	DeinterleaveStereo(MixSoundBuffer, MixFloatBuffer[0], MixFloatBuffer[1], nCount);
#endif // MPT_INTMIXER
	float *pMixL = MixFloatBuffer[0];
	float *pMixR = MixFloatBuffer[1];

	const bool positionChanged = HasPositionChanged();
	if((m_MixerSettings.PluginLatencyCompensation || m_MixerSettings.PluginProcessingWorkers >= 2) && ProcessPluginsCompensated(nCount, positionChanged))
	{
#ifdef MPT_INTMIXER
		FloatToStereoMix(MixFloatBuffer[0], MixFloatBuffer[1], MixSoundBuffer, nCount, FloatToInt);
#else
		InterleaveStereo(MixFloatBuffer[0], MixFloatBuffer[1], MixSoundBuffer, nCount);
#endif
		return;
	}
	if(!m_MixerSettings.PluginLatencyCompensation)
		ResetPluginRenderState();

	m_pluginDiagnostics.current.fallback = m_MixerSettings.PluginProcessingWorkers >= 2
		? "Explicit renderer unavailable" : "Workers disabled";
	const auto serialStart = PluginClockNanoseconds();
	// Process Plugins
	for(PLUGINDEX plug = 0; plug < MAX_MIXPLUGINS; plug++)
	{
		SNDMIXPLUGIN &plugin = m_MixPlugins[plug];
		if (plugin.pMixPlugin != nullptr
			&& plugin.pMixPlugin->m_MixState.pMixBuffer != nullptr
			&& plugin.pMixPlugin->m_mixBuffer.Ok())
		{
			IMixPlugin *pObject = plugin.pMixPlugin;
			if(!plugin.IsMasterEffect() && !plugin.pMixPlugin->ShouldProcessSilence() && !(plugin.pMixPlugin->m_MixState.dwFlags & SNDMIXPLUGINSTATE::psfHasInput))
			{
				// If plugin has no inputs and isn't a master plugin, we shouldn't let it process silence if possible.
				// I have yet to encounter a VST plugin which actually sets this flag.
				bool hasInput = false;
				for(PLUGINDEX inPlug = 0; inPlug < plug; inPlug++)
				{
					if(m_MixPlugins[inPlug].GetOutputPlugin() == plug)
					{
						hasInput = true;
						break;
					}
				}
				if(!hasInput)
				{
					continue;
				}
			}

			bool isMasterMix = false;
			float *plugInputL = pObject->m_mixBuffer.GetInputBuffer(0);
			float *plugInputR = pObject->m_mixBuffer.GetInputBuffer(1);

			if (pMixL == plugInputL)
			{
				isMasterMix = true;
				pMixL = MixFloatBuffer[0];
				pMixR = MixFloatBuffer[1];
			}
			SNDMIXPLUGINSTATE &state = plugin.pMixPlugin->m_MixState;
			float *pOutL = pMixL;
			float *pOutR = pMixR;

			if (!plugin.IsOutputToMaster())
			{
				PLUGINDEX nOutput = plugin.GetOutputPlugin();
				if(nOutput > plug && nOutput < MAX_MIXPLUGINS
					&& m_MixPlugins[nOutput].pMixPlugin != nullptr)
				{
					IMixPlugin *outPlugin = m_MixPlugins[nOutput].pMixPlugin;
					if(!(state.dwFlags & SNDMIXPLUGINSTATE::psfSilenceBypass)) outPlugin->ResetSilence();

					if(outPlugin->m_mixBuffer.Ok())
					{
						pOutL = outPlugin->m_mixBuffer.GetInputBuffer(0);
						pOutR = outPlugin->m_mixBuffer.GetInputBuffer(1);
					}
				}
			}

			/*
			if (plugin.multiRouting) {
				int nOutput=0;
				for (int nOutput=0; nOutput < plugin.nOutputs / 2; nOutput++) {
					destinationPlug = plugin.multiRoutingDestinations[nOutput];
					pOutState = m_MixPlugins[destinationPlug].pMixState;
					pOutputs[2 * nOutput] = plugInputL;
					pOutputs[2 * (nOutput + 1)] = plugInputR;
				}

			}*/

			if (plugin.IsMasterEffect())
			{
				if (!isMasterMix)
				{
					float *pInL = plugInputL;
					float *pInR = plugInputR;
					for (uint32 i=0; i<nCount; i++)
					{
						pInL[i] += pMixL[i];
						pInR[i] += pMixR[i];
						pMixL[i] = 0;
						pMixR[i] = 0;
					}
				}
				pMixL = pOutL;
				pMixR = pOutR;

				if(masterHasInput)
				{
					// Samples or plugins are being rendered, so turn off auto-bypass for this master effect.
					if(plugin.pMixPlugin != nullptr) plugin.pMixPlugin->ResetSilence();
					SNDMIXPLUGIN *chain = &plugin;
					PLUGINDEX out = chain->GetOutputPlugin(), prevOut = plug;
					while(out > prevOut && out < MAX_MIXPLUGINS)
					{
						chain = &m_MixPlugins[out];
						prevOut = out;
						out = chain->GetOutputPlugin();
						if(chain->pMixPlugin)
						{
							chain->pMixPlugin->ResetSilence();
						}
					}
				}
			}

			if(plugin.IsBypassed() || (plugin.IsAutoSuspendable() && (state.dwFlags & SNDMIXPLUGINSTATE::psfSilenceBypass)))
			{
				const float * const pInL = plugInputL;
				const float * const pInR = plugInputR;
				for (uint32 i=0; i<nCount; i++)
				{
					pOutL[i] += pInL[i];
					pOutR[i] += pInR[i];
				}
			} else
			{
				if(positionChanged)
					pObject->PositionChanged();
				pObject->Process(pOutL, pOutR, nCount);

				state.inputSilenceCount += nCount;
				if(plugin.IsAutoSuspendable() && pObject->GetNumOutputChannels() > 0 && state.inputSilenceCount >= m_MixerSettings.gdwMixingFreq * 4)
				{
					bool isSilent = true;
					for(uint32 i = 0; i < nCount; i++)
					{
						if(pOutL[i] >= FLT_EPSILON || pOutL[i] <= -FLT_EPSILON
							|| pOutR[i] >= FLT_EPSILON || pOutR[i] <= -FLT_EPSILON)
						{
							isSilent = false;
							break;
						}
					}
					if(isSilent)
					{
						state.dwFlags |= SNDMIXPLUGINSTATE::psfSilenceBypass;
					} else
					{
						state.inputSilenceCount = 0;
					}
				}
			}
			state.dwFlags &= ~SNDMIXPLUGINSTATE::psfHasInput;
		}
	}
	m_pluginDiagnostics.current.one += PluginClockNanoseconds() - serialStart;
#ifdef MPT_INTMIXER
	FloatToStereoMix(pMixL, pMixR, MixSoundBuffer, nCount, FloatToInt);
#else
	InterleaveStereo(pMixL, pMixR, MixSoundBuffer, nCount);
#endif // MPT_INTMIXER
}


OPENMPT_NAMESPACE_END
