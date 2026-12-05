#pragma once

// Balance correction for SkeletalModel: joint-bias + contact-force KKT solving.
// Fixed bundled GLM + C++17 standard library only.

#include <glm/glm.hpp>

#include <vector>

namespace SA
{
	struct BalanceJoint
	{
		unsigned int bone;
		glm::dvec3 axis;
		double lower;
		double upper;
		double stiffness;
	};

	struct BalanceMass
	{
		unsigned int bone;
		glm::dvec3 local;
		double mass;
	};

	struct BalanceContact
	{
		unsigned int bone;
		glm::dvec3 local;
		glm::dvec3 anchor;
		glm::dvec3 normal;
		glm::dvec3 tangentU;
		glm::dvec3 tangentV;
		double friction;
	};

	struct BalanceConfig
	{
		std::vector<BalanceJoint>  joints;
		std::vector<BalanceMass>   masses;
		std::vector<BalanceContact> contacts;

		glm::dmat4 objectToWorld;
		glm::dvec3 gravity;

		double forceWeight;
		double tolerance;
		unsigned int maxIterations;
	};

	struct BalanceResult
	{
		std::vector<double>       angles;
		std::vector<glm::dvec3>   forces;
		std::vector<double>       equalityMultipliers;
		std::vector<double>       inequalityMultipliers;

		glm::dvec3 worldCenterOfMass;

		double objective;
		double equalityInf;
		double violationInf;
		double stationarityInf;
		double complementarityInf;

		unsigned int iterations;
	};
}
